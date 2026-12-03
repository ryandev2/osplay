# ADR-0002: Route the Windows mouse to the MacBook display

- **Status:** Accepted
- **Date:** 2026-12-03

## Context

[ADR-0001](0001-forward-windows-mouse-to-mac.md) authorizes mouse events on the Mac's virtual displays while Windows shows them. The viewer sends absolute positions in a stream window and the host validates them against active virtual-display bounds. The physical built-in display has no viewer stream. Ryan wants the same Windows mouse to cross to the built-in screen and back while the MacBook keyboard stays local.

## Decision

Offer a second scope in the existing per-session Mac approval: the three shared displays plus the physical built-in display. Leave the existing shared-displays-only scope available. The Windows viewer keeps capturing only while its own viewer window has pointer control. At a bottom edge it can enter a temporary relative-pointer mode, keeping the Windows pointer anchored within its viewer window. The Mac applies it only inside the built-in display. Returning through the top of that display re-enters the middle shared display. The Windows stop shortcut, viewer focus or capture loss, display removal, consent revocation, session close and Mac lock all end the handoff and release buttons.

Negotiate the extended scope before using it. Continue to send literal clicks and releases on the authenticated session. Rate-limit relative motion and validate the target and current grant. The existing macOS Accessibility grant is still required. The built-in screen is never added to capture, and the MacBook keyboard stays local.

## Alternatives Considered

- **Keep the existing virtual-display scope.** Simplest and supported by older clients. The Windows mouse cannot reach the MacBook panel.
- **Expose a virtual viewer stream for the MacBook panel.** Makes mapping simple, but unnecessarily exposes pixels from the built-in display and consumes a viewer stream.
- **Use global Windows input capture.** Allows capture without viewer focus, but expands control outside the approved viewer windows and changes Windows-wide behavior.

## Consequences

- **Impact: High.** This is an opt-in extension of ADR-0001's trust boundary and changes the protocol plus both clients. Older clients only use the original scope. Both builds retain existing paired-device state.
- **Verification:** Test first-time scoped consent, edge entry and return, mouse buttons and focus loss, confirmation downgrade, cropped display edges, a locked Mac and local keyboard input on the physical MacBook panel. Disable the extended scope to roll back.
