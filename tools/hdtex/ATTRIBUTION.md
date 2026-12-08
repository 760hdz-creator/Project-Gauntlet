# HD texture pack: attribution

The textures in this pack are derived from the game's own textures (the pack holds no original game files; it is
useless without your own copy of the game). They were enlarged with these models:

| Model | Author | Licence | Used for |
| --- | --- | --- | --- |
| 4xTextureDAT2_otf | Philip Hofmann (Helaman) | CC BY 4.0 | 4x upscale of all colour textures |
| Stable Diffusion XL base 1.0 | Stability AI | CreativeML Open RAIL++-M | redraw of selected textures |
| controlnet-tile-sdxl-1.0 | xinsir | Apache-2.0 | layout lock for the redraw |
| sdxl-vae-fp16-fix | madebyollin | MIT | VAE for the redraw |

Fonts, name labels and masks (alpha-only textures) are enlarged without a model (tools/hdtex/upscale_alpha.py).

Tools: tools/hdtex/extract.py, upscale.py, upscale_alpha.py, redraw.py in the Project Gauntlet repository.
