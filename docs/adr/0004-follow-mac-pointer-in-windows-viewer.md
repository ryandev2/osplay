# ADR-0004: Follow the Mac pointer inside the Windows viewer

- **Status:** Proposed
- **Date:** 2026-12-03

## Context

ADR-0001 limits Windows input to an authorized session. ADR-0002 adds an optional path onto the MacBook display. The Windows viewer now draws a native pointer during the grant, so the Mac trackpad can move the host cursor without the Windows view showing its new location. The user wants to alternate both devices without ending the grant.

## Decision

Negotiate trackpad position updates within the existing authenticated mouse grant. Reuse cursor metadata on the shared display streams. Windows may align its local pointer only inside a visible Osplay window and while its own input is idle. Suppress the synthetic move from the outgoing input path. Never let a host cursor update move the Windows pointer while the viewer is outside its presentation context, during a local button hold, or into another application. End the physical-panel handoff if native Mac movement crosses back into a shared display.

## Alternatives Considered

- Turning off Windows mouse forwarding would restore the video cursor but require reauthorizing or repeatedly switching pointer modes.
- Drawing an independent remote pointer could leave a stale physical Windows pointer in another place when the user resumes using it.

## Consequences

- **Impact: Medium.** Both clients require a compatible build. The protocol reuses bounded, authenticated cursor metadata and preserves the legacy interpretation across older builds.
- Verify active and revoked grants, cursor jumps between monitors, the right monitor's usable region, MacBook handoff, Windows button capture, rapid alternation and no movement outside the viewer.
