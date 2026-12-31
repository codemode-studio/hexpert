import Foundation
import Testing
@testable import HexpertCore

struct ReplyBoardTests {
    private let flights = UUID(), stock = UUID(), hotel = UUID()

    private func change(_ keep: RepliesRequest.Keep? = nil, erase: [Int] = []) -> RepliesRequest {
        RepliesRequest(keep: keep, erase: erase, repliesRequest: "r1")
    }

    @Test func `a reply stays until the next request replaces it, unless the assistant keeps it`() throws {
        var board = ReplyBoard()
        board.show(flights, asked: true)
        try board.apply(change(.previous))
        board.show(stock, asked: true)
        #expect(board.ids == [flights, stock])
        board.show(hotel, asked: true)
        #expect(board.ids == [flights, hotel], "Only the reply that was kept outlives the next one")
        board.moveOn()
        #expect(board.ids == [flights], "A local command clears the newest reply too")
        board.clear()
        #expect(board.ids.isEmpty, "Stopping Hexpert clears kept replies too")
    }

    @Test func `asking not to erase keeps every reply until they are cleared`() throws {
        var board = ReplyBoard()
        board.show(flights, asked: true)
        try board.apply(change(.all))
        board.show(stock, asked: true)
        board.show(hotel, asked: true)
        #expect(board.ids == [flights, stock, hotel])
        try board.apply(change(erase: [2]))
        #expect(board.ids == [flights, hotel])
        try board.apply(change(RepliesRequest.Keep.none))
        #expect(board.ids.isEmpty)
        board.show(flights, asked: true)
        board.show(stock, asked: true)
        #expect(board.ids == [stock])
    }

    @Test func `news nobody asked for doesn't take away an unread reply`() {
        var board = ReplyBoard()
        board.show(flights, asked: true)
        board.show(stock, asked: false)
        #expect(board.ids == [flights, stock])
        board.show(hotel, asked: true)
        #expect(board.ids == [hotel])
    }

    @Test func `a number that isn't on screen changes nothing`() {
        var board = ReplyBoard()
        board.show(flights, asked: true)
        #expect(throws: ToolError.self) { try board.apply(change(erase: [2])) }
        #expect(throws: ToolError.self) { try board.apply(change()) }
        #expect(board.ids == [flights])
    }
}
