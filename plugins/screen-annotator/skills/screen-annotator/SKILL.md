---
name: screen-annotator
description: Use when a user asks where a button or menu is in a currently open Windows app, asks to circle, highlight, or point to it on their PC, or asks to clear a screen annotation. 지금 열린 앱에서 버튼·메뉴가 어디 있는지 찾기, 화면에 동그라미·메모 표시하기, 주석 지우기.
---
# Screen Annotator

For live Windows location guidance, start with the `screen-annotator` MCP tools. Example request “지금 열려 있는 엑셀에서 인쇄 영역 메뉴가 어디 있어?”

1. Call `inspect_window` for the app. If the tools are deferred, search for `screen-annotator inspect_window annotate` first. If several windows match, select the window by title and retry with its ID.
2. Find the requested location in the returned image and call `annotate` with its `frame_id`. Use `box: [x, y, width, height]` for the default ellipse or set `shape: "rectangle"` for a rectangular outline. For `shape: "arrow"`, use `to: [x, y]` for the tip. Add `from: [x, y]` to draw flow between two points in the same window. Use an optional short `comment` in the user's language to identify the marked item or tell the user what to do there. If the frame is stale, inspect the window again.
3. When the user wants several locations marked at once, create the first mark with `annotate` and pass `append: true` for each additional mark. Use the latest `frame_id` for the window that contains each location. To add to marks already on screen, pass `append: true` on the first call as well.

For “표시 지워줘,” call `clear` on this server to dismiss all marks. If the MCP tools are unavailable, report that status. General app instructions can be answered in text. Requests to click or type use the relevant app-control tools.

## Usages

- Location guidance
- Easy educating
- Noticing without the interface

If it is not need more, `clear` it.
