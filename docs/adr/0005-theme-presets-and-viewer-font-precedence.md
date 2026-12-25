# Theme Presets & Live Viewer Font-Size Ownership

**Status:** accepted

`ui::Theme` and `ui::ThemePalette` remain immutable, data-driven preset token structs (describing palette colors, bevel metrics, and static default typography tokens) so post-v1.0 Custom Themes can swap presets cleanly without scattering hardcoded `RGB(...)` literals across painters. In v1.0, live per-session viewer zoom (**`View > Font Size`** `12px`–`20px` presets and `Ctrl+=` / `Ctrl+-` / `Ctrl+0`) is owned by `ui::FontLoader::base_body_font_dip_` (persisted via `viewer.font_size_dip` in `session.ini`), which scales note View Mode and Edit Mode text proportionally across the **Main Window** and all open **Pop-Out Note Windows** while keeping window chrome pinned to `Theme::typography.ui_chrome_dip` (`12px`).

## Considered Options

- **Unifying `FontLoader::base_body_font_dip_` into a Mutable `Theme` Instance in v1.0:** Couples user zoom state with visual theme presets and forces wider `Theme` mutation/invalidation plumbing across chrome painters before Custom Themes exist.
- **Inlining Classic Colors Directly into Painters:** Removes `ThemePalette` indirection now, but creates high rework when post-v1.0 Custom Themes are introduced.

## Consequences

- Painters and `ClassicWindowSurface` must continue reading colors exclusively from `ThemePalette` (never introducing new hardcoded `RGB(...)` literals).
- Live viewer font-size changes flow strictly through `AppCoordinator::set_viewer_font_size_dip` → `FontLoader::set_base_body_font_dip` → `refresh_viewer_typography()`, leaving `Theme` preset tokens immutable in v1.0.
