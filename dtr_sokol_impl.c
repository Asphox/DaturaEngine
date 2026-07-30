/*
 * dtr_sokol_impl.c
 * -----------------
 * Unite de compilation UNIQUE regroupant toutes les implementations Sokol + stb.
 * Un seul SOKOL_IMPL / STB_IMAGE_IMPLEMENTATION dans tout le projet : partout
 * ailleurs (main.cpp, tools/view_dtrs.cpp, ...) on n'inclut que les declarations.
 *
 * Backend : D3D11 (defini au niveau projet via SOKOL_D3D11 dans le .vcxproj).
 * sokol_app.h auto-linke d3d11 / dxgi / user32 / gdi32 / dwmapi via
 * #pragma comment(lib, ...) sous MSVC -- rien a configurer cote editeur de liens.
 *
 * SOKOL_NO_ENTRY : le moteur possede son propre `int main()` (dans main.cpp) et
 * demarre la boucle via dtr_run() -> sapp_run() (cf. dtr_sokol_backend.cpp).
 * Sans ce define, sokol_app.h genererait un WinMain()/main() qui entrerait en
 * conflit ; NO_ENTRY laisse l'application fournir son point d'entree et exposer
 * sapp_run(). (Remplace l'ancien SOKOL_WIN32_FORCE_MAIN.)
 *
 * Ordre impose : sokol_glue.h APRES sokol_app.h + sokol_gfx.h (il reference les
 * deux API et ne les inclut pas lui-meme).
 */
#define SOKOL_IMPL
#define SOKOL_NO_ENTRY

#include "sokol_log.h"
#include "sokol_app.h"
#include "sokol_gfx.h"
#include "sokol_glue.h"

/* Decodage PNG (remplace sf::Image), utilise par --generate_map dans main.cpp. */
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#include "stb_image.h"
