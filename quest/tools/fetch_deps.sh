#!/bin/bash
# Baixa as dependencias do DevilutionX 1.5.5 por git (o proxy bloqueia os .tar.gz do GitHub).
set -e
P=$(cd "$(dirname "$0")/../patches" && pwd)
D=${1:-"$HOME/questvr-deps"}; mkdir -p $D; cd $D
get(){ n=$1; url=$2; ref=$3; [ -d $n/.git ] && return 0; mkdir -p $n; (cd $n && git init -q && git remote add origin $url && git fetch -q --depth 1 origin $ref && git checkout -q FETCH_HEAD) && echo "$n ok"; }
get SDL2 https://github.com/libsdl-org/SDL.git release-2.32.0
get SDL_audiolib https://github.com/realnc/SDL_audiolib.git cc1bb6af8d4cf5e200259072bde1edd1c8c5137e
get SDL_image https://github.com/libsdl-org/SDL_image.git release-2.0.5
get asio https://github.com/diasurgical/asio.git 4bcf552fcea3e1ae555dde2ab33bc9fa6770da4d
get libfmt https://github.com/diasurgical/fmt.git e421e854efcb21ee641349bab604d91b34af26b8
get libmpq https://github.com/diasurgical/libmpq.git b78d66c6fee6a501cc9b95d8556a129c68841b05
get libpng https://github.com/glennrp/libpng.git 0a158f3506502dfa23edfc42790dfaed82efba17
get libsmackerdec https://github.com/diasurgical/libsmackerdec.git 91e732bb6953489077430572f43fc802bf2c75b2
get simpleini https://github.com/brofield/simpleini.git 56499b5af5d2195c6acfc58c4630b70e0c9c4c21
get zlib https://github.com/madler/zlib.git v1.2.13
# Correcoes de som: saida AAudio propria (v39) e limitador de picos na mistura (v35).
for x in SDL2:SDL2-audio SDL_audiolib:SDL_audiolib-limiter; do
  (cd ${x%%:*} && { git apply --reverse --check $P/${x##*:}.patch 2>/dev/null || { git apply $P/${x##*:}.patch && echo "${x##*:} ok"; }; })
done
# Headers do OpenXR 1.1.53 no caminho que o build.gradle espera.
if [ ! -d openxr/aar/prefab/modules/headers/include/openxr ]; then
  git clone -q --depth 1 --branch release-1.1.53 https://github.com/KhronosGroup/OpenXR-SDK.git openxr-sdk
  mkdir -p openxr/aar/prefab/modules/headers/include
  cp -r openxr-sdk/include/openxr openxr/aar/prefab/modules/headers/include/
  echo "openxr ok"
fi
