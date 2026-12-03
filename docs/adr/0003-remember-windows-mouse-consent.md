# ADR-0003: Remember Windows mouse consent per paired PC

- **Status:** Accepted
- **Date:** 2026-12-03

## Context

ADR-0001 and ADR-0002 require approval on the Mac every session. Ryan wants the built-in panel included by default and fewer repeated prompts. Pairing is distinct from permission to drive the pointer.

## Decision

Default the first approval to shared displays plus the built-in MacBook panel when negotiated. Offer to remember the explicit approval for one Windows device's authenticated public-key identity and chosen scope. Saving another PC replaces the saved approval. Future explicit mouse requests from that identity can reuse the saved consent while macOS Accessibility is granted and the Mac is sharing and unlocked. Keep consent for one session available. Let the user remove the saved approval from the Mac, including by removing the paired device. Losing an active grant still releases held buttons and ends input.

## Alternatives Considered

- Per-session approval remains available and does not store a long-lived grant.
- Deriving pointer permission from pairing would extend control to all paired devices and is outside this decision.

## Consequences

- **Impact: High.** This extends consent lifetime without changing the protocol or captured displays.
- Test first consent, reconnect, unrelated and unpaired peers, narrower scope, revocation and macOS permission loss.
