name: build-3ds

on:
  workflow_dispatch:
  push:

jobs:
  build:
    runs-on: ubuntu-latest
    container: devkitpro/devkitarm
    steps:
      - uses: actions/checkout@v4

      - name: Install 3DS libraries
        run: dkp-pacman -Sy --noconfirm 3ds-dev 3ds-examples

      - name: Build
        run: |
          cp -r /opt/devkitpro/examples/3ds/templates/application build
          cp main.c build/source/main.c
          cd build
          sed -i 's/^LIBS.*/LIBS := -lcitro2d -lcitro3d -lctru -lm/' Makefile
          make

      - uses: actions/upload-artifact@v4
        with:
          name: browser-3dsx
          path: build/*.3dsx
