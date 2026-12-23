# OBS game capture: keep to one window

`vulkan-capture-largest-window.patch` changes the Vulkan game capture hook of
[OBS Studio](https://github.com/obsproject/obs-studio) (GPLv2 or later).

A Vulkan program that shows two windows (Azahar with "Separate Windows") makes the hook free and restart the
capture on every present. With this patch only the largest window that is still being presented is captured.

The workflow builds `graphics-hook64.dll` from the OBS release named in it.
