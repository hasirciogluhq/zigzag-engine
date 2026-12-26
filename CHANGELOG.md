# Changelog

## [1.0.0-rc.2](https://github.com/hasirciogluhq/zigzag-engine/compare/v1.0.0-rc.1...v1.0.0-rc.2) (2026-12-26)


### Features

* add compute passes, 3D textures, RG16F and storage writes to graphics ([5572cde](https://github.com/hasirciogluhq/zigzag-engine/commit/5572cdef65210ba5ad73fbaea7c9d523afff5643))
* draw normal, roughness and reflectance per pixel for post effects that want them ([44c50ec](https://github.com/hasirciogluhq/zigzag-engine/commit/44c50ecab0f01071ac044ba251b38ab215b7fb8f))
* effects can read the picture before its transparent draws and draw at the output size ([900840b](https://github.com/hasirciogluhq/zigzag-engine/commit/900840b266bafdab948faced7a5519ace27e835f))
* give the graphics module the game's variables in startDrawing ([01a4c06](https://github.com/hasirciogluhq/zigzag-engine/commit/01a4c06972d4d51245cc8a0e1343046ce8ffe2ce))
* give views a history and jitter for post effects, halve pass sizes per side, tell setup functions the effect's name ([74146c9](https://github.com/hasirciogluhq/zigzag-engine/commit/74146c9d8559f57e2cc989bac17238f3118ef8b3))
* let a game pick LODs by its own rule and use add-on packages ([2f2306d](https://github.com/hasirciogluhq/zigzag-engine/commit/2f2306d7b6dce6975c839852d9a316aeb5abba00))
* let post effects darken the ambient light and the sun per pixel before the scene is lit ([dafcd93](https://github.com/hasirciogluhq/zigzag-engine/commit/dafcd93151b08ca2bcf8f87199bfff86e0b46e65))
* let post effects read each other's images, with a format, image list and setup per pass ([f526a34](https://github.com/hasirciogluhq/zigzag-engine/commit/f526a34fb6e1b3310551adb0adecd38675d6e31b))
* let post effects say what they need, keep images per view, run at the scene's size and use compute passes ([bd442f7](https://github.com/hasirciogluhq/zigzag-engine/commit/bd442f71e7443c34d7ed9a6a0bad3abf75b0895f))
* measure what each GPU pass costs with graphics_gpu_times ([abe6189](https://github.com/hasirciogluhq/zigzag-engine/commit/abe61895e71969742ac9ac6e31c6c55c2d0166b4))
* tell a game whether one post effect can draw ([8d8855e](https://github.com/hasirciogluhq/zigzag-engine/commit/8d8855e81f2edbb2be88c030acd41a83d4745c19))
* tell post effects how many frames of the view came before ([26f6603](https://github.com/hasirciogluhq/zigzag-engine/commit/26f66033ead5968322b5cd9f099da7516418fbd4))
* tell post effects where each pixel was one frame ago ([458b6b8](https://github.com/hasirciogluhq/zigzag-engine/commit/458b6b8e48cf5a5dde0df132d7c8b5724d5f66a4))


### Bug fixes

* read the red channel of normal maps the right way round, and the green one from behind ([1856eb3](https://github.com/hasirciogluhq/zigzag-engine/commit/1856eb3ee82988efbdedf892ccde759127cca05d))

## [1.0.0-rc.1](https://github.com/hasirciogluhq/zigzag-engine/compare/v0.1.0...v1.0.0-rc.1) (2026-12-25)


### ci

* run on main and pull requests only ([ba2f820](https://github.com/hasirciogluhq/zigzag-engine/commit/ba2f820d96472dcae2a91b4efe126152e3a03757))


### Features

* dynamic meshes, scene depth for transparent materials and shadow atlas reads ([c5f9806](https://github.com/hasirciogluhq/zigzag-engine/commit/c5f9806650c77f72358c2ab415c872e41880842f))


### Bug fixes

* always load SDL3 as one shared library, also on a Mac without Homebrew's SDL3 ([9e8ce4c](https://github.com/hasirciogluhq/zigzag-engine/commit/9e8ce4cc07c5bd4f27d25ac398b4e76d89de6a33))
* draw with Vulkan on Windows by default, D3D12 has no shaders ([29c91a3](https://github.com/hasirciogluhq/zigzag-engine/commit/29c91a3800214b850f1c2dbd15fc73a452089d81))


### Build and packaging

* link libsodium as a shared library on Linux ([f0ad6a0](https://github.com/hasirciogluhq/zigzag-engine/commit/f0ad6a01097060bffdd1df2d3d61c2ec0ed6ce9d))
* pin the versions of the third-party libraries ([18c95a4](https://github.com/hasirciogluhq/zigzag-engine/commit/18c95a464b42b6c1cf0c386940b4a92a328d1d2b))
* take SDL's X11 and Wayland headers from the system on Linux ([dec916a](https://github.com/hasirciogluhq/zigzag-engine/commit/dec916a32531b517426c79873aade99b9842e3a0))


### Documentation

* describe the SDK, choosing modules and releases; ci: run xmake outside MSYS on Windows ([4a5a6ae](https://github.com/hasirciogluhq/zigzag-engine/commit/4a5a6ae06d30fec2404b6e0a2b66a4abce533955))
* say what CI proves on Linux and Windows ([1ff64c9](https://github.com/hasirciogluhq/zigzag-engine/commit/1ff64c97ba7436d3dfdb9d3ecf13a24e128559b8))
