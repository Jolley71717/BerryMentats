# Art

The thumbnail and the header banner on the Nexus page are drawn from simple shapes (a gray metal lid with a rim, a blue envelope flap)
in the style of the game's Berry Mentats box, with three open fonts. Any new image for the mod uses the same fonts and
colours, so they match.

## Fonts

| Text            | Font                                                            | License                    |
|-----------------|-----------------------------------------------------------------|----------------------------|
| "Berry"         | [Yellowtail](https://fonts.google.com/specimen/Yellowtail), by Astigmatic | Apache 2.0       |
| "MENTATS"       | [Anton](https://fonts.google.com/specimen/Anton)                | SIL Open Font License 1.1  |
| "For Fallout 4" | [Share Tech Mono](https://fonts.google.com/specimen/Share+Tech+Mono) | SIL Open Font License 1.1 |

All three are from Google Fonts (github.com/google/fonts: `apache/yellowtail`, `ofl/anton`, `ofl/sharetechmono`). The
font files are not kept in this repository; the images are, on the Nexus page.

## Colours

| Part                         | Colour    |
|------------------------------|-----------|
| Outer rim (outside the lid)  | `#4a4540` |
| Lid                          | `#bdb7b0` |
| Inset seam line              | `#6b6560` |
| Envelope flap                | `#7cc3d6` |
| Flap edge line               | `#4f97ad` |
| "Berry" and "For Fallout 4"  | `#24468f` |
| "MENTATS"                    | `#a8231c` |

Grain: gray specks at 8 to 24% opacity over the lid, from a fixed random seed (7), so every render looks the same.

## Sizes

- Thumbnail: 1920 × 1080.
- Header banner: 1300 × 372 (Nexus's recommended size; its cropper keeps that shape).

## Shapes (thumbnail, 1920 × 1080)

- Lid: a rounded rectangle from (26, 26) to (1893, 1053), 26 px corner radius; the rim fills everything outside it.
- Inset seam: a rounded outline from (42, 42) to (1877, 1037), 5 px wide, 18 px radius, like a pressed seam.
- Flap: a triangle from (70, 70) to (1850, 70) with its point at (960, 520), edged with an 8 px line.

The header banner scales these by about 0.68 (an 18 px rim), with the flap shallower to fit, and the same gap above
"MENTATS", between it and "For Fallout 4", and below.
