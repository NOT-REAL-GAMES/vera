# Source from the project root when using a locally extracted Ubuntu validation layer.
export VK_LAYER_PATH="$PWD/.deps/validation/usr/share/vulkan/explicit_layer.d${VK_LAYER_PATH:+:$VK_LAYER_PATH}"
export LD_LIBRARY_PATH="$PWD/.deps/validation/usr/lib/x86_64-linux-gnu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
