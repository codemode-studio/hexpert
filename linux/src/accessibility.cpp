#include <atspi/atspi.h>
#include "accessibility.h"

#include <QMutex>

namespace Accessibility {

bool connect() {
    static QMutex mutex;
    const QMutexLocker lock(&mutex);
    if (atspi_is_initialized() || atspi_init() == 0)
        return true;
    // libatspi counts a failed start as initialized, then aborts the program on the next call.
    atspi_exit();
    return false;
}

}
