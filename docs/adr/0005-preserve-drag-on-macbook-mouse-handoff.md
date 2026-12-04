# ADR-0005: Preserve a drag when returning from the MacBook display

- **Status:** Proposed
- **Date:** 2026-12-04

## Context

[ADR-0002](0002-route-windows-mouse-to-built-in-mac-display.md) routes the Windows mouse to the MacBook within the authenticated mouse grant. Both apps clear their button state on every return to the shared displays. This ends a drag even while the Windows button is held.

## Decision

When both apps advertise protocol minor 7 or later, preserve the held buttons across a normal return from the MacBook to a shared display. Retain the viewer's existing capture for a drag. Send the new absolute position and reconcile releases that could have arrived on the old target after the host switched. Use the existing exit message and its existing request ID. Earlier peers continue to release buttons on return. Keep the existing grant revocation and cleanup on focus or capture loss, display removal, Mac lock and disconnect.

## Alternatives Considered

- Keep releasing at every return. This interrupts a drag.
- Replay a new button press at the shared display. This starts a new gesture and loses the window currently being dragged.

## Consequences

- **Impact: Medium.** Both clients must support the new behavior. The transport, granted displays and permission model are unchanged.
- Verify dragging onto a shared display, button release near the transition, capture and focus loss, and mixed-version sessions. Returning either client to minor 6 restores the old behavior.
