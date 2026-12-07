# MapExplorationSync agent instructions

- Consume only the installed public Cabbird SDK
- Plugin identity, name, author and version come from `plugins/MapExplorationSync/manifest.json`; CMake generates descriptor metadata
- User-visible strings use the SDK Localizer initialized in Load, English fallbacks, and `locales/zh-CN.json`; no Chinese full stops
- Keep callbacks within Lifecycle, Game, Render and Worker domains
- Persist user settings through `cabbird.config`, save on Worker and flush on Stop
- Compatibility data, if introduced, belongs in `profile/compatibility.profile.json`
- Use the `windows-vs2022` / `windows-relwithdebinfo` presets and `tools/package.ps1`
- Fixtures and temporary verification scripts belong only in ignored `.temp/`
- Before delivery, build, validate with `cabbird-plugin validate`, run the upstream i18n checker, and run `git diff --check`
