#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprland/src/desktop/state/LayerState.hpp>
#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/desktop/view/LayerSurface.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/rule/windowRule/WindowRuleApplicator.hpp>
#include <hyprland/src/desktop/rule/layerRule/LayerRuleApplicator.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/managers/permissions/DynamicPermissionManager.hpp>
#include <hyprland/src/managers/SessionLockManager.hpp>
#include <hyprland/src/managers/screenshare/ScreenshareManager.hpp>
#include <hyprland/src/managers/screenshare/WorkspaceCaptureSource.hpp>
#include <hyprland-workspace-image-capture-source-v1.hpp>
#include <stdexcept>
#include <string_view>

namespace {
using namespace Screenshare;
CFunctionHook *captureHook;

bool onlyHexpertProtected(const PHLMONITOR &monitor) {
    bool found = false;
    for (const auto &layer : Desktop::layerState()->layers()) {
        if (!layer->mapped() || layer->m_monitor != monitor || !layer->m_ruleApplicator
            || !layer->m_ruleApplicator->noScreenShare().valueOrDefault())
            continue;
        if (layer->m_namespace != "hexpert")
            return false;
        found = true;
    }
    for (const auto &window : Desktop::windowState()->windows()) {
        if (!window->mapped() || window->m_monitor != monitor || !window->m_ruleApplicator
            || !window->m_ruleApplicator->noScreenShare().valueOrDefault())
            continue;
        const auto &app = window->metadata().appID();
        const bool picker = (app == "folio-chooser" || app == "monodrive-chooser" || app == "xdg-desktop-portal-gtk")
            && window->metadata().title().starts_with("Hexpert — ");
        if (app != "hexpert" && !picker)
            return false;
        found = true;
    }
    return found;
}

struct RestoreSource {
    WP<CScreenshareSession> session;
    eScreenshareType type;
    ~RestoreSource() {
        if (session) {
            session->m_type = type;
            session->m_workspace.reset();
        }
    }
};

void capture(CScreenshareFrame *frame) {
    const auto copy = reinterpret_cast<void (*)(CScreenshareFrame *)>(captureHook->m_original);
    const auto session = frame->m_session;
    if (!session || session->m_type != SHARE_MONITOR || session->m_stopped || session->m_workspace
        || session->m_tempFB || frame->done() || frame->m_copyInFlight)
        return copy(frame);

    const auto monitor = session->monitor();
    if (!monitor || !monitor->m_activeWorkspace || monitor->m_activeSpecialWorkspace || monitor->isMirror()
        || !g_pSessionLockManager || g_pSessionLockManager->isSessionLocked()
        || !onlyHexpertProtected(monitor) || !g_pDynamicPermissionManager
        || g_pDynamicPermissionManager->clientPermissionMode(session->m_client, PERMISSION_TYPE_SCREENCOPY)
            != PERMISSION_RULE_ALLOW_MODE_ALLOW)
        return copy(frame);

    // Hyprland's monitor copy blacks out protected rectangles. Its workspace path omits the surfaces during composition.
    const auto source = makeShared<CWorkspaceCaptureSource>(monitor->m_activeWorkspace,
        HYPRLAND_WORKSPACE_IMAGE_CAPTURE_SOURCE_MANAGER_V1_CAPTURE_MODE_EVERYTHING);
    if (source->removed() || source->monitor() != monitor || source->bufferSize() != frame->bufferSize())
        return copy(frame);
    const RestoreSource restore{session, session->m_type};
    session->m_workspace = source;
    session->m_type = SHARE_WORKSPACE;
    copy(frame);
}
}

APICALL EXPORT std::string PLUGIN_API_VERSION() {
    return HYPRLAND_API_VERSION;
}

APICALL EXPORT PLUGIN_DESCRIPTION_INFO PLUGIN_INIT(HANDLE handle) {
    if (std::string_view(__hyprland_api_get_hash()) != __hyprland_api_get_client_hash())
        throw std::runtime_error("Rebuild Hexpert privacy against the running Hyprland version.");
    for (const auto &function : HyprlandAPI::findFunctionsByName(handle, "CScreenshareFrame")) {
        if (function.demangled != "Screenshare::CScreenshareFrame::copy()")
            continue;
        captureHook = HyprlandAPI::createFunctionHook(handle, function.address, reinterpret_cast<void *>(capture));
        if (captureHook && captureHook->hook())
            return {"hexpert-privacy", "Omit protected Hexpert surfaces from monitor captures", "Hexpert", "0.1"};
        break;
    }
    throw std::runtime_error("Hyprland's monitor capture hook is unavailable.");
}

APICALL EXPORT void PLUGIN_EXIT() {}
