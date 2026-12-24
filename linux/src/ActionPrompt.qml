import QtQuick

PromptLayout {
    id: prompt
    readonly property var actions: backend.actions.pending ? backend.actions : backend.background
    readonly property var choices: actions.needsAnswer ? actions.choices : []
    symbol: actions.reviewRequired ? "lock" : actions.needsAnswer ? "question" : ""
    text: actions.reviewRequired ? qsTr("Private request") : actions.question
    detail: actions.detail
    buttons: [{text: actions.needsAnswer ? qsTr("Skip") : qsTr("Decline"), run: () => actions.decline()}]
        .concat(choices.map((choice, index) => ({text: choices.length > 1 ? (index + 1) + ". " + choice : choice, run: () => actions.answer(choice)})))
        .concat(actions.needsAnswer ? [{text: qsTr("Type Answer"), primary: !choices.length, run: () => backend.edit(true)}]
            : [{text: actions.reviewRequired ? qsTr("Review") : actions.verb, primary: true,
                run: () => actions.reviewRequired ? actions.review() : actions.approve()}])
    onChosen: index => buttons[index].run()
}
