{ pkgs, ... }:

let
  pico-sdk = pkgs.fetchgit {
    url = "https://github.com/raspberrypi/pico-sdk.git";
    rev = "bddd20f928ce76142793bef434d4f75f4af6e433"; # 2.1.1
    hash = "sha256-8ru1uGjs11S2yQ+aRAvzU53K8mreZ+CC3H+ijfctuqg=";
    fetchSubmodules = true;
  };
in
{
  packages = [
    pkgs.cmake
    pkgs.gcc-arm-embedded
    pkgs.ninja
    pkgs.picotool
  ];

  # SDK 2.1.1's bundled pioasm omits <cstdint>; GCC 15 no longer accepts it.
  env.CXXFLAGS = "-include cstdint";
  env.PICO_SDK_PATH = pico-sdk;
}
