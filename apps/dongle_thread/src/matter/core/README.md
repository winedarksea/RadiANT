# `core/` — Nordic-licensed code, not Apache-2.0

The nine source files in this folder come from the nRF Connect SDK's
`matter_bridge` application (NCS v3.4.0). They are licensed under
**`LicenseRef-Nordic-5-Clause`**, not under this repository's Apache-2.0
licence, and RadiANT's changes to them (marked `RadiANT:`) are under the same
Nordic licence as the file they sit in.

What that licence means for you in practice:

- **Nordic silicon only.** Clause 4 allows use only with a Nordic Semiconductor
  integrated circuit. This app only builds for nRF chips anyway: the code sits
  on NCS's own Matter layer (`Nrf::Matter`, `Nrf::PersistentStorage`), which
  exists only in Nordic's SDK.
- **Keep the headers.** Each file carries its licence in its header; keep it
  when you copy or change the file.
- **Do not copy this code into Apache-2.0 parts of RadiANT** (`radiant/**`, the
  other apps, the tools).

The full inventory, and the licence of the ZAP data model beside this folder,
are in [`docs/third-party.md`](../../../../../docs/third-party.md).
