# ADR-0001: Forward the Windows mouse to macOS

- **Status:** Proposed
- **Date:** 2026-12-03

## Context

The Windows viewer presents three virtual macOS displays. Ryan wants to use a mouse that stays connected to the Windows PC while typing on the physical MacBook keyboard. The upstream [development plan](../../DEVPLAN.md) excludes forwarding viewer input. The [security model](../SECURITY_MODEL.md) pairs devices to share video and audio. Pairing alone does not grant permission to control the Mac. This fork has no earlier ADRs in `docs/adr/`.

## Decision

Add an optional Windows mouse mode to the existing Osplay apps. It will cover pointer movement, clicks, dragging and scrolling inside the Windows viewer's presentation windows. Capture begins only after the viewer opts in and the Mac approves the current session. The Mac requires Accessibility permission to post pointer events. An immediate disable control returns the mouse to Windows. The MacBook keyboard remains local.

Reuse the mouse-event construction and button-release patterns from [Osdrop 0.2.0](https://github.com/akinalpfdn/osdrop/tree/v0.2.0/macos/Osdrop/Services/Input) with MIT attribution. Use the existing Osplay connection and pairing. Negotiate the capability on both ends before sending input. Motion can be coalesced and bounded. Button and scroll events use authenticated, ordered delivery. The host checks that each target belongs to that viewer's active stream and that coordinates are inside its visible area, including the shortened right display. Release held buttons when control is disabled, a display disappears or the session ends.

## Alternatives Considered

- **Use Osdrop alongside Osplay.** Existing cross-device input with mature capture safeguards. Requires two applications and separate pairing, which Ryan declined.
- **Bundle the entire Osdrop mesh in Osplay.** Reuses its network and input stack. Adds a second connection and wider keyboard, clipboard and file-sharing capabilities for a mouse-only request.
- **Retain display-only Osplay.** Keeps the existing trust boundary. Requires moving or re-pairing the mouse to the Mac.

## Consequences

- **Impact: High.** The protocol, Windows viewer and Mac host gain a remote-input capability. Video-only sessions and existing pairing records remain compatible. Older clients retain video and audio through capability negotiation.
- **Security and operations.** Both clients require a new build for mouse forwarding. Test against a physical Windows PC for click, drag, scroll, mixed DPI, display edges and continued MacBook typing. Verify disabled and unapproved sessions, incompatible clients, display removal and disconnect cleanup. Roll back by disabling mouse mode or returning to the existing builds.
