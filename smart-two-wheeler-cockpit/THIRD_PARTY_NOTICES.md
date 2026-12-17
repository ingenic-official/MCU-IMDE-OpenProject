# Third-party notices

This repository contains the Smart Two-Wheeler Cockpit application source,
configuration, documentation, and embedded or optional runtime resources. It
does not include the G32S10 SDK, vendor wireless libraries, compiler toolchains,
or general-purpose middleware; those dependencies are supplied by the company
SDK and retain their upstream licenses and notices.

The following categories are outside the Apache-2.0 license for the project's
original source code:

- **SDK and vendor components:** G32S10 SDK, board support, DPU/DSI/I2D/JPEGD/
  MSC drivers, IMDE middleware, SKW6621 vendor stack, IMAF, LVGL integration,
  and related SDK components retain their respective licenses.
- **Vehicle icons:** Selected dashboard symbols are recorded with source,
  author, license, and modification information in
  `project/Dashboard/ldash/assets/vehicle-icons/ATTRIBUTION.md` and
  `catalog.csv`. The pack includes CC BY-SA 3.0, CC BY-SA 4.0, CC0, public
  domain, and Apache-2.0 material; corresponding texts are stored under
  `project/Dashboard/ldash/assets/vehicle-icons/licenses/`.
- **Hack font:** The bundled Hack font and derived LVGL font data are covered by
  `project/Dashboard/ldash/fonts/Hack-LICENSE.md` (MIT and Bitstream Vera
  terms).
- **Dashboard artwork and audio:** The user-supplied dashboard background,
  needle geometry, icons, and boot/turn-signal audio are project resources.
  Attribution and redistribution rights for those assets must be reviewed with
  the project owner before commercial redistribution.
- **Visual design reference:** The visual direction was informed by the
  NinebotDash cockpit reference, copyright (c) 2026 Fancy (zyfzsi), source
  `https://github.com/zyfzsi/NinebotDash`, GPL-3.0-only. No upstream project
  name, NoneBot branding, logo, or trademark is included in the product UI.
  Public redistribution of any asset that is a derivative of GPL-3.0-only
  material must comply with GPL-3.0-only and the corresponding source-offer
  requirements; review this boundary before making a public release.

All third-party files remain subject to their own licenses. Where no license
is separately identified, no additional license is asserted by the project
license.
