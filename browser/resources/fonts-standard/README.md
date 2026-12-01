# DaliNira standard font set

An optional, bundled set of fonts that gives every DaliNira installation the same
font list. It exists for strict fingerprinting resistance: when enabled, Gecko sees
only these fonts instead of whatever is installed on the system.

Nothing reads this bundle unless that mode is enabled; it is not used by default.

Layout: `fonts/<group>/<file>` under the bundle root. The Gecko content sandbox only
reads fonts from `<entry>/fonts` for each `XDG_DATA_DIRS` entry, so the root is
meant to be prepended to `XDG_DATA_DIRS`. `fonts.conf.in` is a template; the host
substitutes `@DALINIRA_STANDARD_FONTS_DIR@` (the `fonts` directory) and
`@DALINIRA_STANDARD_FONTS_CACHE@` (a private cache directory).

All fonts are licensed under the SIL Open Font License 1.1 (full texts in
`LICENSES/`). `MANIFEST.sha256` lists the SHA-256 of every font file.

| File | Family | Licence | Copyright |
|---|---|---|---|
| fonts/cjk/NotoSansCJK-Bold.ttc | Noto Sans CJK JP | OFL-1.1 | © 2014-2021 Adobe (http://www.adobe.com/). |
| fonts/cjk/NotoSansCJK-Regular.ttc | Noto Sans CJK JP | OFL-1.1 | © 2014-2021 Adobe (http://www.adobe.com/). |
| fonts/liberation/LiberationMono-Bold.ttf | Liberation Mono | OFL-1.1 | Digitized data copyright (c) 2010 Google Corporation. Copyright (c) 2012 Red Hat, Inc. |
| fonts/liberation/LiberationMono-BoldItalic.ttf | Liberation Mono | OFL-1.1 | Digitized data copyright (c) 2010 Google Corporation. Copyright (c) 2012 Red Hat, Inc. |
| fonts/liberation/LiberationMono-Italic.ttf | Liberation Mono | OFL-1.1 | Digitized data copyright (c) 2010 Google Corporation. Copyright (c) 2012 Red Hat, Inc. |
| fonts/liberation/LiberationMono-Regular.ttf | Liberation Mono | OFL-1.1 | Digitized data copyright (c) 2010 Google Corporation. Copyright (c) 2012 Red Hat, Inc. |
| fonts/liberation/LiberationSans-Bold.ttf | Liberation Sans | OFL-1.1 | Digitized data copyright (c) 2010 Google Corporation. Copyright (c) 2012 Red Hat, Inc. |
| fonts/liberation/LiberationSans-BoldItalic.ttf | Liberation Sans | OFL-1.1 | Digitized data copyright (c) 2010 Google Corporation. Copyright (c) 2012 Red Hat, Inc. |
| fonts/liberation/LiberationSans-Italic.ttf | Liberation Sans | OFL-1.1 | Digitized data copyright (c) 2010 Google Corporation. Copyright (c) 2012 Red Hat, Inc. |
| fonts/liberation/LiberationSans-Regular.ttf | Liberation Sans | OFL-1.1 | Digitized data copyright (c) 2010 Google Corporation. Copyright (c) 2012 Red Hat, Inc. |
| fonts/liberation/LiberationSerif-Bold.ttf | Liberation Serif | OFL-1.1 | Digitized data copyright (c) 2010 Google Corporation. Copyright (c) 2012 Red Hat, Inc. |
| fonts/liberation/LiberationSerif-BoldItalic.ttf | Liberation Serif | OFL-1.1 | Digitized data copyright (c) 2010 Google Corporation. Copyright (c) 2012 Red Hat, Inc. |
| fonts/liberation/LiberationSerif-Italic.ttf | Liberation Serif | OFL-1.1 | Digitized data copyright (c) 2010 Google Corporation. Copyright (c) 2012 Red Hat, Inc. |
| fonts/liberation/LiberationSerif-Regular.ttf | Liberation Serif | OFL-1.1 | Digitized data copyright (c) 2010 Google Corporation. Copyright (c) 2012 Red Hat, Inc. |
| fonts/noto/NotoColorEmoji.ttf | Noto Color Emoji | OFL-1.1 | Copyright 2022 Google Inc. |
| fonts/noto/NotoNaskhArabic-Bold.ttf | Noto Naskh Arabic | OFL-1.1 | Copyright 2022 The Noto Project Authors (https://github.com/notofonts/arabic) |
| fonts/noto/NotoNaskhArabic-Regular.ttf | Noto Naskh Arabic | OFL-1.1 | Copyright 2022 The Noto Project Authors (https://github.com/notofonts/arabic) |
| fonts/noto/NotoSans-Bold.ttf | Noto Sans | OFL-1.1 | Copyright 2022 The Noto Project Authors (https://github.com/notofonts/latin-greek-cyrillic |
| fonts/noto/NotoSans-BoldItalic.ttf | Noto Sans | OFL-1.1 | Copyright 2022 The Noto Project Authors (https://github.com/notofonts/latin-greek-cyrillic |
| fonts/noto/NotoSans-Italic.ttf | Noto Sans | OFL-1.1 | Copyright 2022 The Noto Project Authors (https://github.com/notofonts/latin-greek-cyrillic |
| fonts/noto/NotoSans-Regular.ttf | Noto Sans | OFL-1.1 | Copyright 2022 The Noto Project Authors (https://github.com/notofonts/latin-greek-cyrillic |
| fonts/noto/NotoSansArabic-Bold.ttf | Noto Sans Arabic | OFL-1.1 | Copyright 2022 The Noto Project Authors (https://github.com/notofonts/arabic) |
| fonts/noto/NotoSansArabic-Regular.ttf | Noto Sans Arabic | OFL-1.1 | Copyright 2022 The Noto Project Authors (https://github.com/notofonts/arabic) |
| fonts/noto/NotoSansDevanagari-Bold.ttf | Noto Sans Devanagari | OFL-1.1 | Copyright 2022 The Noto Project Authors (https://github.com/notofonts/devanagari) |
| fonts/noto/NotoSansDevanagari-Regular.ttf | Noto Sans Devanagari | OFL-1.1 | Copyright 2022 The Noto Project Authors (https://github.com/notofonts/devanagari) |
| fonts/noto/NotoSansHebrew-Bold.ttf | Noto Sans Hebrew | OFL-1.1 | Copyright 2024 The Noto Project Authors (https://github.com/notofonts/hebrew) |
| fonts/noto/NotoSansHebrew-Regular.ttf | Noto Sans Hebrew | OFL-1.1 | Copyright 2024 The Noto Project Authors (https://github.com/notofonts/hebrew) |
| fonts/noto/NotoSansMath-Regular.ttf | Noto Sans Math | OFL-1.1 | Copyright 2022 Google LLC. All Rights Reserved. |
| fonts/noto/NotoSansMono-Bold.ttf | Noto Sans Mono | OFL-1.1 | Copyright 2022 The Noto Project Authors (https://github.com/notofonts/latin-greek-cyrillic |
| fonts/noto/NotoSansMono-Regular.ttf | Noto Sans Mono | OFL-1.1 | Copyright 2022 The Noto Project Authors (https://github.com/notofonts/latin-greek-cyrillic |
| fonts/noto/NotoSansThai-Bold.ttf | Noto Sans Thai | OFL-1.1 | Copyright 2022 The Noto Project Authors (https://github.com/notofonts/thai) |
| fonts/noto/NotoSansThai-Regular.ttf | Noto Sans Thai | OFL-1.1 | Copyright 2022 The Noto Project Authors (https://github.com/notofonts/thai) |
| fonts/noto/NotoSerif-Bold.ttf | Noto Serif | OFL-1.1 | Copyright 2022 The Noto Project Authors (https://github.com/notofonts/latin-greek-cyrillic |
| fonts/noto/NotoSerif-BoldItalic.ttf | Noto Serif | OFL-1.1 | Copyright 2022 The Noto Project Authors (https://github.com/notofonts/latin-greek-cyrillic |
| fonts/noto/NotoSerif-Italic.ttf | Noto Serif | OFL-1.1 | Copyright 2022 The Noto Project Authors (https://github.com/notofonts/latin-greek-cyrillic |
| fonts/noto/NotoSerif-Regular.ttf | Noto Serif | OFL-1.1 | Copyright 2022 The Noto Project Authors (https://github.com/notofonts/latin-greek-cyrillic |
