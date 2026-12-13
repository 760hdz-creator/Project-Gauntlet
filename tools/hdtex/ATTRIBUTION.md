# HD texture pack: attribution

The textures in this pack are derived from the game's own textures (the pack holds no original game files; it is
useless without your own copy of the game). They were enlarged with these models:

| Model | Author | Licence | Used for |
| --- | --- | --- | --- |
| 4xTextureDAT2_otf | Philip Hofmann (Helaman) | CC BY 4.0 | 4x upscale of all colour textures |
| RealESRGAN_x4plus | Xintao Wang and others (Real-ESRGAN) | BSD 3-Clause | dithered paintings (selection screen figures and skies), after the dither is averaged away |
| 4xBHI_dat2_real | Philip Hofmann (Helaman) | CC BY 4.0 | 4x upscale of the movies |
| Stable Diffusion XL base 1.0 | Stability AI | CreativeML Open RAIL++-M | redraw of selected textures |
| controlnet-tile-sdxl-1.0 | xinsir | Apache-2.0 | layout lock for the redraw |
| sdxl-vae-fp16-fix | madebyollin | MIT | VAE for the redraw |

Fonts, name labels and masks (alpha-only textures) are enlarged without a model (tools/hdtex/upscale_alpha.py).

The HD movies (movies.py) are derived from the game's own movies in the same way. They are shared as a free community
pack and need your own copy of the game.

The table of metal and smooth textures in the game (materials.py) was sorted with CLIP ViT-B/32
(openai/clip-vit-base-patch32, MIT licence). No model output of it is in the pack.

Tools: tools/hdtex/extract.py, upscale.py, upscale_alpha.py, redraw.py, dedither.py, movies.py, materials.py in the Project Gauntlet repository.
