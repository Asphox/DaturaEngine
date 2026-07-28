#include <iostream>
#include <thread>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <chrono>
#include <Windows.h>

#include "dtr_camera.h"
#include "dtr.h"
#include "dtr_draw_command.h"
#include "dtrt/dtrt.h"

#include "voxtrot.hpp"

// Debug "reveal" : Espace active un mode ralenti qui rejoue la construction de la
// frame en n'affichant que les N premières draw commands (N croît chaque frame de 0
// jusqu'au total, puis reboucle). Purement côté rendu (VTC2SFML) : ni le moteur ni le
// buffer de draw commands ne sont touchés. Ordre = ordre d'émission des commandes
// (propre/gauche->droite en mono ; entrelacé par tâche en multi).
static bool s_debug_slowmo = false;
static int  s_debug_reveal = 0;          // nb de draw commands affichées cette frame
static int  s_debug_reveal_step = 16;   // commandes ajoutées par frame (H = -, J = +)

#ifdef DTR_MEASURE_HFUSION
#include <vector>
#include <unordered_set>

// -- Mesure (debug) : potentiel de fusion horizontale des draw commands. --
// Parcourt le buffer de draw commands terminé et compte les spans FILLED_RECT
// qui possèdent, dans la colonne immédiatement à gauche, un span identique
// (bot, top, color). Chacun de ces spans serait éliminé par une coalescence
// horizontale (fusionné dans le rect voisin, élargi), donc :
//     réduction possible (%) = mergeable / total * 100
// Mesure pure : ne modifie pas le buffer. Robuste à l'ordre des tâches (on
// range par cmd.filled_rect.left). Inclut les spans de sprites (peu nombreux)
// faute de tag distinguant terrain et billboards.
static double measure_hfusion_reduction(DTR_GraphicalContext& gc,
                                        std::size_t& out_total,
                                        std::size_t& out_mergeable)
{
    DTR_DrawCommand* draw_command = dtr_graphical_context_get_draw_command_buffer(&gc);
    uint16_t width_resolution, height_resolution;
    dtr_graphical_context_get_render_resolution(&gc, &width_resolution, &height_resolution);

    // Range chaque FILLED_RECT dans sa colonne, encodé en clé (color|bot|top).
    std::vector<std::vector<uint64_t>> per_col(width_resolution);
    std::size_t total = 0;

    for (std::size_t i = 0; draw_command[i].type != DTR_DCT_END; )
    {
        const DTR_DrawCommand& cmd = draw_command[i];
        if (cmd.type == DTR_DCT_JUMP) { i += cmd.jump.value; continue; }
        if (cmd.type == DTR_DCT_FILLED_RECT)
        {
            const uint64_t key =
                  ((uint64_t)cmd.filled_rect.color.rgba << 32)
                | ((uint64_t)(uint16_t)cmd.filled_rect.bot << 16)
                |  (uint64_t)(uint16_t)cmd.filled_rect.top;
            const int col = cmd.filled_rect.left;
            if (col >= 0 && col < (int)width_resolution)
                per_col[(std::size_t)col].push_back(key);
            total++;
        }
        i++;
    }

    // Un span de la colonne c est fusionnable si la colonne c-1 contient la
    // même clé (spans adjacents identiques -> un seul rect élargi).
    std::size_t mergeable = 0;
    std::unordered_set<uint64_t> left_keys;
    for (std::size_t c = 1; c < (std::size_t)width_resolution; c++)
    {
        left_keys.clear();
        left_keys.insert(per_col[c - 1].begin(), per_col[c - 1].end());
        for (uint64_t key : per_col[c])
            if (left_keys.count(key)) mergeable++;
    }

    out_total = total;
    out_mergeable = mergeable;
    return total ? (100.0 * (double)mergeable / (double)total) : 0.0;
}
#endif // DTR_MEASURE_HFUSION

// draw_limit : nombre maximum de FILLED_RECT converties (le reste est ignoré). Sert
// au mode ralenti (révèle la frame progressivement). Par défaut illimité.
void VTC2SFML(DTR_GraphicalContext& gc, sf::VertexArray& v, std::size_t& nb_draw_command, std::size_t draw_limit = (std::size_t)-1)
{
	const DTR_Camera& camera = *dtr_graphical_context_get_camera(&gc);
	uint16_t* zbuffer = dtr_graphical_context_get_zbuffer(&gc);
	DTR_DrawCommand* draw_command = dtr_graphical_context_get_draw_command_buffer(&gc);
    uint16_t width_resolution;
    uint16_t height_resolution;
    dtr_graphical_context_get_render_resolution(&gc, &width_resolution, &height_resolution);
    nb_draw_command = 0;
    v.clear();
    const float largeur_px_per_render_col = (float)WIDTH / (float)width_resolution;
    const float hauteur_px_per_render_line = (float)HEIGHT / (float)height_resolution;

	size_t indice_draw_command = 0;
    while (draw_command[indice_draw_command].type != DTR_DrawCommandEType::DTR_DCT_END)
    {
        if (draw_command[indice_draw_command].type == DTR_DrawCommandEType::DTR_DCT_JUMP)
        {
            indice_draw_command += draw_command[indice_draw_command].jump.value;
            continue;
        }
        else if (draw_command[indice_draw_command].type == DTR_DrawCommandEType::DTR_DCT_FILLED_RECT)
        {
            if (nb_draw_command >= draw_limit)
                break;                              // mode ralenti : on s'arrête au plafond
            const auto& cmd = draw_command[indice_draw_command];
            nb_draw_command++;

            const sf::Color color = reinterpret_cast<const sf::Color&>(cmd.filled_rect.color);
            const float left_x  = cmd.filled_rect.left  * largeur_px_per_render_col;
            const float right_x = cmd.filled_rect.right * largeur_px_per_render_col;
            const float bot_y   = static_cast<float>(HEIGHT) - hauteur_px_per_render_line * cmd.filled_rect.bot;
            const float top_y   = static_cast<float>(HEIGHT) - hauteur_px_per_render_line * cmd.filled_rect.top;

            sf::Vertex bl; bl.color = color; bl.position = { left_x,  bot_y };
            sf::Vertex br; br.color = color; br.position = { right_x, bot_y };
            sf::Vertex tl; tl.color = color; tl.position = { left_x,  top_y };
            sf::Vertex tr; tr.color = color; tr.position = { right_x, top_y };

            // Stitch the previous quad's strip to this one with degenerate triangles.
            // Two stitch vertices are required (not one): duplicate the last vertex of the
            // previous strip, then the first vertex (BL) of this new strip. This collapses
            // the four bridging triangles to zero area AND keeps strip parity even, so the
            // next real triangle has the correct winding.
            if (v.getVertexCount() > 0)
            {
                v.append(v[v.getVertexCount() - 1]);
                v.append(bl);
            }

            v.append(bl);
            v.append(br);
            v.append(tl);
            v.append(tr);
        }
        indice_draw_command++;
    }
}

void ZBUFFERDRAW(DTR_GraphicalContext& gc, sf::VertexArray& v)
{
    // On s'assure que le VertexArray est configur� pour dessiner des TriangleStrip.
    v.clear();

    const DTR_Camera& camera = *dtr_graphical_context_get_camera(&gc);
    uint16_t* zbuffer = dtr_graphical_context_get_zbuffer(&gc);
    DTR_DrawCommand* draw_command = dtr_graphical_context_get_draw_command_buffer(&gc);
    uint16_t width_resolution;
    uint16_t height_resolution;
    dtr_graphical_context_get_render_resolution(&gc, &width_resolution, &height_resolution);


    float largeur_px_per_render_col = (float)WIDTH / (float)width_resolution;
    float hauteur_px_per_render_line = (float)HEIGHT / (float)height_resolution;

    for (std::size_t i_col = 0; i_col < width_resolution; i_col++)
    {
        // --- "Point de couture" entre les colonnes ---
        // Si ce n'est pas la premi�re colonne, on ajoute des sommets pour cr�er
        // des triangles d�g�n�r�s. Cela permet de "sauter" � la nouvelle colonne
        // sans casser le strip et sans dessiner de polygone visible entre les deux.
        if (v.getVertexCount() > 0)
        {
            // 1. Dupliquer le dernier sommet de la colonne pr�c�dente.
            v.append(v[v.getVertexCount() - 1]);

            // 2. Calculer et dupliquer le premier sommet de la nouvelle colonne.
            // (La couleur n'a pas d'importance ici, c'est juste pour la position).
            float first_x = i_col * largeur_px_per_render_col;
            float first_y = static_cast<float>(HEIGHT); // Le bas de l'�cran (y pour i_line=0)
            sf::Vertex vtx;
            vtx.position = sf::Vector2f(first_x, first_y);
            v.append(vtx);
        }

        std::size_t i_line = 0;
        while (i_line < height_resolution)
        {
            // �TAPE 1: Regrouper les lignes verticales de m�me couleur.
            uint16_t start_zvalue = zbuffer[i_col * height_resolution + i_line];
            std::size_t start_line = i_line;
            std::size_t end_line = start_line;

            // On avance tant que la ligne suivante existe et a la m�me valeur z.
            while (end_line + 1 < height_resolution &&
                zbuffer[i_col * height_resolution + end_line + 1] == start_zvalue)
            {
                end_line++;
            }

            // �TAPE 2: D�finir les propri�t�s du rectangle (segment vertical) � dessiner.

            // Note : Votre code de base utilisait `uint8_t zvalue`. J'utilise ici `uint16_t` 
            // pour correspondre � la signature de la fonction (zbuffer est un `uint16_t*`).
            // Ligne modifi�e (proche = blanc, loin = noir)
            uint8_t gray_value = static_cast<uint8_t>((1.0f - (static_cast<float>(start_zvalue) / 65535.0f)) * 255.0f);
            sf::Color color(gray_value, gray_value, gray_value);

            float rect_left_x = i_col * largeur_px_per_render_col;
            float rect_right_x = rect_left_x + largeur_px_per_render_col;

            // Coordonn�es Y en espace �cran (Y=0 en haut).
            float rect_bot_y = static_cast<float>(HEIGHT) - (start_line * hauteur_px_per_render_line);
            float rect_top_y = static_cast<float>(HEIGHT) - ((end_line + 1) * hauteur_px_per_render_line);

            // --- "Point de couture" entre les segments de couleurs diff�rentes ---
            // Si ce n'est pas le premier segment dans la colonne, on fait un "saut"
            // pour changer de couleur proprement.
            if (i_line > 0)
            {
                v.append(v[v.getVertexCount() - 1]); // Dupliquer le dernier sommet du segment pr�c�dent
                sf::Vertex vtx;
                vtx.position = sf::Vector2f(rect_left_x, rect_bot_y);
                vtx.color = color;
                v.append(vtx); // Dupliquer le premier du nouveau
            }

            // �TAPE 3: Ajouter les 4 sommets du rectangle au VertexArray.
            // L'ordre (Bas-Gauche, Bas-Droit, Haut-Gauche, Haut-Droit) forme un quad�
            // correct avec un TriangleStrip.
            sf::Vertex vtx;
            vtx.color = color;
            vtx.position = sf::Vector2f(rect_left_x, rect_bot_y);
            v.append(sf::Vertex(vtx));  // Bottom-Left
            vtx.position = sf::Vector2f(rect_right_x, rect_bot_y);
            v.append(sf::Vertex(vtx));  // Bottom-Right
            vtx.position = sf::Vector2f(rect_left_x, rect_top_y);
            v.append(sf::Vertex(vtx)); // Top-Left
            vtx.position = sf::Vector2f(rect_right_x, rect_top_y);
            v.append(sf::Vertex(vtx)); // Top-Right

            // �TAPE 4: Avancer au-del� du segment qu'on vient de traiter.
            i_line = end_line + 1;
        }
    }
}

// Sprite directionnel : N frames (rotation autour de l'axe vertical) stockées de façon
// contiguë, frame-major, au format RGBA8888 (= format des draw commands, zéro conversion
// au rendu). pixel(f,u,v) = frames[(f*height + v)*width + u], v=0 = ligne du HAUT.
// Pointé par DTR_BillboardSprite.data.
struct DirectionalSprite
{
    uint16_t width = 0;
    uint16_t height = 0;
    uint16_t num_directions = 0;   // N (>=1)
    std::vector<DTR_ColorRGBA8888> frames;
};

static DTR_ColorRGBA8888 hsv_to_rgba8888(float h_deg, float s, float v, uint8_t a)
{
    const float c = v * s;
    const float hp = h_deg / 60.0f;
    const float xq = c * (1.0f - fabsf(fmodf(hp, 2.0f) - 1.0f));
    float r = 0.f, g = 0.f, b = 0.f;
    if (hp < 1.f) { r = c; g = xq; }
    else if (hp < 2.f) { r = xq; g = c; }
    else if (hp < 3.f) { g = c; b = xq; }
    else if (hp < 4.f) { g = xq; b = c; }
    else if (hp < 5.f) { r = xq; b = c; }
    else { r = c; b = xq; }
    const float m = v - c;
    DTR_ColorRGBA8888 col;
    col.r = (uint8_t)((r + m) * 255.0f);
    col.g = (uint8_t)((g + m) * 255.0f);
    col.b = (uint8_t)((b + m) * 255.0f);
    col.a = a;
    return col;
}

// Génère un sprite directionnel de test : disque (coins transparents), teinte de fond qui
// tourne avec l'angle (hue = f/N), et un marqueur blanc vertical qui balaie -> la frame
// affichée change nettement quand on tourne autour du sprite.
static void make_test_directional_sprite(DirectionalSprite& out, uint16_t W, uint16_t H, uint16_t N)
{
    out.width = W; out.height = H; out.num_directions = N;
    DTR_ColorRGBA8888 transparent; transparent.rgba = 0; // a = 0
    out.frames.assign((size_t)N * W * H, transparent);

    const float cx = (W - 1) * 0.5f, cy = (H - 1) * 0.5f;
    const float radius = (W < H ? W : H) * 0.5f;
    for (uint16_t f = 0; f < N; ++f)
    {
        const DTR_ColorRGBA8888 base = hsv_to_rgba8888(360.0f * f / (float)N, 1.0f, 1.0f, 255);
        const uint16_t marker_u = (uint16_t)(((f + 0.5f) / (float)N) * W); // colonne index qui balaie
        for (uint16_t v = 0; v < H; ++v)
        {
            for (uint16_t u = 0; u < W; ++u)
            {
                const float du = u - cx, dv = v - cy;
                if (du * du + dv * dv > radius * radius)
                    continue; // hors du disque => reste transparent
                DTR_ColorRGBA8888 col = base;
                if (u == marker_u) { col.r = 255; col.g = 255; col.b = 255; } // marqueur blanc
                col.a = 255;
                out.frames[((size_t)f * H + v) * W + u] = col;
            }
        }
    }
}

// Émet un span vertical [bot, top) à la colonne x (1 px de large) de couleur rgba.
static inline void emit_sprite_span(DTR_GraphicalContext* gc, DTR_DrawCommand* dc,
                                    int x, int bot, int top, uint32_t rgba)
{
    if (top <= bot) return;
    uint32_t i;
    dtr_graphical_context_claim_draw_commands(gc, 1, &i);
    dc[i].type = DTR_DCT_FILLED_RECT;
    dc[i].filled_rect.left = (int16_t)x;
    dc[i].filled_rect.right = (int16_t)(x + 1);
    dc[i].filled_rect.bot = (int16_t)bot;
    dc[i].filled_rect.top = (int16_t)top;
    dc[i].filled_rect.color.rgba = rgba;
}

void render_sprite_billboard(DTR_ParamBillboardSpriteCustomRenderer* params)
{
    DTR_GraphicalContext* gc = params->graphical_context;
    uint16_t* zbuffer = dtr_graphical_context_get_zbuffer(gc);
    DTR_DrawCommand* draw_command = dtr_graphical_context_get_draw_command_buffer(gc);
    uint16_t width_resolution, height_resolution;
    dtr_graphical_context_get_render_resolution(gc, &width_resolution, &height_resolution);

    const DTR_BillboardSprite* sprite = params->billboard_sprite;
    const DirectionalSprite* dir = (const DirectionalSprite*)sprite->data;
    if (dir == nullptr || dir->frames.empty())
        return;
    const auto& si = params->sprite_info;
    const uint16_t W = dir->width, H = dir->height, N = dir->num_directions;

    // --- Choix de la frame selon l'angle de vue (déjà calculé par le moteur, basé position) ---
    int frame = 0;
    if (N > 1)
    {
        const float TWO_PI = 2.0f * (float)M_PI;
        frame = (int)lroundf(si.view_angle_from_facing / TWO_PI * (float)N) % (int)N;
        if (frame < 0) frame += N;
    }
    const DTR_ColorRGBA8888* frame_base = &dir->frames[(size_t)frame * W * H];

    // Ratios sur les bornes NON clippées (le clipping écran ne doit pas étirer la texture).
    const float inv_w_screen = 1.0f / (si.screen_right - si.screen_left);
    const float inv_h_screen = 1.0f / (si.screen_top - si.screen_bot); // top > bot (row 0 = bas)

    const int x0 = (int)fmaxf(0.0f, ceilf(si.screen_left));
    const int x1 = (int)fminf((float)width_resolution, ceilf(si.screen_right));
    const int row0 = (int)fmaxf(0.0f, ceilf(si.screen_bot));
    const int row1 = (int)fminf((float)height_resolution, ceilf(si.screen_top));

    for (int x = x0; x < x1; ++x)
    {
        const float fu = ((x + 0.5f) - si.screen_left) * inv_w_screen;
        int u = (int)(fu * W);
        if (u < 0) u = 0; else if (u >= W) u = W - 1;

        const uint32_t col_base = (uint32_t)x * height_resolution;

        bool run_open = false;
        int run_bot = 0;
        uint32_t run_rgba = 0;

        for (int row = row0; row < row1; ++row)
        {
            // Occlusion terrain par ligne : sprite visible seulement si strictement plus proche.
            if (si.zbuffer_value >= zbuffer[col_base + row])
            {
                if (run_open) { emit_sprite_span(gc, draw_command, x, run_bot, row, run_rgba); run_open = false; }
                continue;
            }
            // Flip vertical : haut de l'écran (row grand) -> v = 0 (haut de la texture).
            const float fb = ((row + 0.5f) - si.screen_bot) * inv_h_screen; // 0 en bas .. 1 en haut
            int v = (int)((1.0f - fb) * H);
            if (v < 0) v = 0; else if (v >= H) v = H - 1;

            const DTR_ColorRGBA8888 texel = frame_base[(size_t)v * W + u];
            if (texel.a == 0) // texel transparent -> trou
            {
                if (run_open) { emit_sprite_span(gc, draw_command, x, run_bot, row, run_rgba); run_open = false; }
                continue;
            }
            if (run_open && texel.rgba == run_rgba)
                continue; // prolonge le span courant
            if (run_open)
                emit_sprite_span(gc, draw_command, x, run_bot, row, run_rgba);
            run_open = true; run_bot = row; run_rgba = texel.rgba;
        }
        if (run_open)
            emit_sprite_span(gc, draw_command, x, run_bot, row1, run_rgba);
    }
}


// Génère la map courante (heightmap empilée 2x + mur rouge en i==700 + bandes
// bleues en j==512±16) et la sérialise dans un fichier .dtrt via l'API dtrt.
// Déclenché par l'argument de ligne de commande --generate_map.
static int generate_map_dtrt(const char* out_path)
{
    sf::Image ground_texture;
    if (!ground_texture.loadFromFile("assets/images/C1W.png"))
    {
        std::cerr << "Unable to load ground texture" << std::endl;
        return -1;
    }
    sf::Image ground_heightmap;
    if (!ground_heightmap.loadFromFile("assets/images/D1.png"))
    {
        std::cerr << "Unable to load heightmap" << std::endl;
        return -1;
    }

    // On tuile les images source (1024x1024) TILE fois sur chaque axe pour obtenir une
    // map beaucoup plus grande (8192x8192 par defaut) : plus de terrain avant d'atteindre
    // le bord (le "trou" noir au loin n'etait que le bord de la map). Reduire TILE a 4/2
    // si la generation est trop lourde en RAM/temps.
    const uint32_t TILE  = 8;
    const uint32_t src_w = ground_heightmap.getSize().x;
    const uint32_t src_h = ground_heightmap.getSize().y;
    const uint32_t W = src_w * TILE;
    const uint32_t H = src_h * TILE;

    dtrt_terrain* terrain = dtrt_new_terrain(W, H);
    if (!terrain)
    {
        std::cerr << "dtrt_new_terrain a echoue (taille non puissance de 2 ?) : "
                  << W << "x" << H << std::endl;
        return -1;
    }

    const auto red  = (DTR_ColorRGBA8888&)sf::Color(sf::Color::Red);
    const auto blue = (DTR_ColorRGBA8888&)sf::Color(sf::Color::Blue);

    for (uint32_t i = 0; i < W; i++)
    {
        const uint32_t ii = i % src_w;  // coordonnee dans la tuile source
        for (uint32_t j = 0; j < H; j++)
        {
            const uint32_t jj = j % src_h;
            DTR_TerrainVoxel vox;
            vox.height = ground_heightmap.getPixel(sf::Vector2u{ ii, jj }).r + 1;
            if (ii == 700 && (jj == 512 - 16 || jj == 512 + 16))
            {
                vox.color = dtr_color_rgba8888_to_rgba8862(red);
                vox.height = 120;
            }
            else if (ii == 700)
                vox.color = dtr_color_rgba8888_to_rgba8862(red);
            else if (jj == 512 - 16 || jj == 512 + 16)
                vox.color = dtr_color_rgba8888_to_rgba8862(blue);
            else
                vox.color = dtr_color_rgba8888_to_rgba8862(
                    reinterpret_cast<DTR_ColorRGBA8888&>(ground_texture.getPixel(sf::Vector2u{ ii, jj })));

            // Une colonne = [Sol, Air, Sol, Sol, Air, Sol] : la heightmap est empilée
            // deux fois, l'air (blanc, alpha=0) est ignoré par le renderer.
            DTR_TerrainVoxel col[6];
            col[0] = vox;
            col[2] = vox;
            DTR_TerrainVoxel air = vox;
            air.color.r = 255; air.color.g = 255; air.color.b = 255; air.color.a = 0;
            air.height = (uint8_t)(255 - vox.height * 2);
            col[1] = air;
            col[3] = col[0];
            col[4] = col[1];
            col[5] = col[2];

            dtrt_push_voxel_column(terrain, col, 6, 0, i, j);
        }
    }

    const dtrt_result r = dtrt_save(terrain, out_path);
    dtrt_free_terrain(terrain);
    if (r != DTRT_OK)
    {
        std::cerr << "dtrt_save a echoue (code " << (int)r << ")" << std::endl;
        return -1;
    }
    std::cout << "Map generee : " << out_path << " (" << W << "x" << H << ")" << std::endl;
    return 0;
}

int main(int argc, char** argv)
{
    for (int ai = 1; ai < argc; ai++)
    {
        if (std::strcmp(argv[ai], "--generate_map") == 0)
            return generate_map_dtrt("map.dtrt");
    }

    const bool renderer_4dof_radial_norm = false;
    const bool renderer_4dof_variable_norm = true;
    const bool renderer_4dof_variable_norm_fast_fmodf = false;
    const bool renderer_6dof_radial = false;

    sf::RenderWindow window(sf::VideoMode({ WIDTH, HEIGHT }), "Voxtrot !");

    // Les sprites ne sont plus câblés à la main ici : ils sont chargés depuis
    // demo.dtrs et DÉCLARÉS au contexte graphique après sa création (voir plus bas).

    // La map n'est plus construite en memoire ici : elle est chargee
    // exclusivement depuis map.dtrt (generee via l'argument --generate_map).
    DTR_TerrainMapVoxel terrain_map = {};
    {
        //const dtrt_result load_result = dtrt_load("dust4x.dtrt", &terrain_map);
        // v4 format only: re-export legacy v3 maps (dust*/rift) before loading them.
        const dtrt_result load_result = dtrt_load("demo_terrain.dtrt", &terrain_map);
        if (load_result != DTRT_OK)
        {
            std::cerr << "Impossible de charger demo_terrain.dtrt (code " << (int)load_result
                      << ")." << std::endl;
            return -1;
        }
    }
    sf::VertexArray v(sf::PrimitiveType::TriangleStrip);
    int num_test = 1;

    float offset_plateforme = 0.0f;

    float mean_render_time = 0.0f;

	DTR_Engine* engine = dtr_create_engine();
	DTR_GraphicalContext* graphical_context = dtr_engine_get_graphical_context(engine);
	DTR_Camera* camera = dtr_graphical_context_get_camera(graphical_context);
	const int render_width = 1920;
	const int render_height = 1080;
	dtr_graphical_context_set_render_resolution(graphical_context, render_width, render_height);
    // Le buffer de draw commands a une capacité par défaut (1M, cf. DTR_CGraphicalContext)
    // et n'est PLUS lié à la résolution : chaque tâche terrain ne consomme que ce qu'elle
    // émet réellement (claim exact + scratch), donc le buffer se remplit sans trous. On
    // pourrait le surdimensionner via dtr_graphical_context_set_max_nb_draw_commands si un
    // jour le terrain dépassait 1M de spans. max_draw_commands_per_ray reste le plafond de
    // spans par colonne (borne une colonne, dimensionne le scratch de tâche).
    const int max_draw_commands_per_ray = 1080;
    // Spawn en overview : reculé derrière le bord proche, centré latéralement et en
    // hauteur, pour cadrer TOUTE la carte dès l'ouverture (dérivé de terrain_map, donc
    // robuste si on change de .dtrt). Le recul en -X (~0.8*largeur) garantit que les
    // coins proches tiennent dans le FOV horizontal (~72°).
    const float map_w = (float)terrain_map.width;
    const float map_h = (float)terrain_map.height;
    // Vue au sol face à +X pour tester les sprites (obstacle + sprites au centre).
    camera->x = 8.0f;
    camera->z = 0.5f * map_h;    // centré latéralement (~64)
    camera->y = 14.0f;           // hauteur d'yeux au-dessus du sol plat
    camera->x_angle = 0.f;
    camera->z_angle = -0.15f;    // très légèrement plongeant
    camera->y_angle = 0.f;       // face à +X (vers l'obstacle et les sprites)
    camera->render_distance = 4000;
    camera->fov = 3.1415f / 2.5f;
    camera->mipmap_aggressiveness = 2.0f;   // defaut (= touche 3) : bon compromis // 0 = off, 1 = neutre, >1 = plus tot
    camera->fisheye_factor = 1.0f;
    camera->aspect_ratio = (float)render_width / (float)render_height;

    // --- Sprites de démo : chargés depuis demo.dtrs et déclarés au contexte ---
    // (posés sur le sol plat ~z=4 de demo_terrain.dtrt, autour de l'obstacle central).
    DTR_SpritePack* sprite_pack = dtr_sprite_pack_load("demo.dtrs");
    DTR_Sprite* runners[4] = { nullptr, nullptr, nullptr, nullptr };
    if (sprite_pack)
    {
        const float ground = 4.0f;   // surface plate de demo_terrain.dtrt
        DTR_SpriteAsset* a_sphere = dtr_sprite_pack_find_asset(sprite_pack, "sphere");
        DTR_SpriteAsset* a_knight = dtr_sprite_pack_find_asset(sprite_pack, "knight");
        DTR_SpriteAsset* a_runner = dtr_sprite_pack_find_asset(sprite_pack, "runner");

        if (a_sphere)
        {
            DTR_Sprite* s = dtr_graphical_context_add_sprite(graphical_context, a_sphere);
            dtr_sprite_set_size(s, 14.f, 14.f);
            dtr_sprite_set_position(s, 52.f, ground + 7.f, 50.f);
        }
        if (a_knight)
        {
            DTR_Sprite* s = dtr_graphical_context_add_sprite(graphical_context, a_knight);
            dtr_sprite_set_size(s, 14.f, 20.f);
            dtr_sprite_set_position(s, 80.f, ground + 10.f, 78.f);
        }
        if (a_runner)
        {
            const int run_anim = dtr_sprite_asset_find_animation(a_runner, "run");
            // Quatre coureurs qui orbitent l'obstacle, écartés de 90° (positions + facing
            // mis à jour chaque frame dans la boucle). Phases d'animation désynchronisées.
            for (int k = 0; k < 4; ++k)
            {
                runners[k] = dtr_graphical_context_add_sprite(graphical_context, a_runner);
                dtr_sprite_set_size(runners[k], 14.f, 20.f);
                dtr_sprite_animation_start(runners[k], run_anim, 0.f, 1);
                dtr_sprite_set_frame(runners[k], (uint16_t)(k * 2));
            }
        }
    }
    else
    {
        std::cerr << "demo.dtrs introuvable : lance le generateur de sprites d'abord." << std::endl;
    }
    float sprite_orbit_t = 0.0f;

    intptr_t current_worker_count = std::thread::hardware_concurrency();
    //intptr_t current_worker_count = 1;
    dtr_engine_set_option(engine, DTR_ENGINE_OPTION_TERRAIN_RENDERER_WORKER_COUNT, (void*)current_worker_count);

    // --- Contrôles FPS : ZQSD pour se déplacer, souris pour regarder, R/F pour monter/descendre ---
    const float move_speed = 120.0f;           // vitesse de déplacement (unités / SECONDE, indép. du framerate)
    const float mouse_sensitivity_yaw = 0.0004f;   // lacet : radians par pixel
    const float mouse_sensitivity_pitch = 0.0015f; // tangage (z_angle) par pixel
    const float pitch_limit = 1.5f;            // borne du tangage (z_angle)
    bool mouse_look_enabled = true; // TEMP TEST
    window.setMouseCursorVisible(false);
    const sf::Vector2i window_center = { (int)window.getSize().x / 2, (int)window.getSize().y / 2 };
    sf::Mouse::setPosition(window_center, window);
    auto time_prev_frame = std::chrono::high_resolution_clock::now(); // pour le delta-time

    while (window.isOpen())
    {
        // Début de la frame complète : on englobe TOUT le travail de l'itération
        // (moteur + SFML : VTC2SFML + window.draw + window.display).
        const auto time_frame_start{ std::chrono::high_resolution_clock::now() };

		dtr_engine_poll_tasks(engine);
		dtr_graphical_context_clear(graphical_context);

        const auto time_start_frame{ std::chrono::high_resolution_clock::now() };
        while (const std::optional event = window.pollEvent())
        {
            if (event->is<sf::Event::Closed>())
                window.close();
            else if(const auto* keyPressed = event->getIf<sf::Event::KeyPressed>())
            {
                switch (keyPressed->scancode)
                {
                case sf::Keyboard::Scan::Escape:
                    // bascule la capture de la souris (pour pouvoir sortir de la fenêtre)
                    mouse_look_enabled = !mouse_look_enabled;
                    window.setMouseCursorVisible(!mouse_look_enabled);
                    if (mouse_look_enabled) sf::Mouse::setPosition(window_center, window);
                    break;
                case sf::Keyboard::Scan::Num0: camera->fov += 0.2; break;
                case sf::Keyboard::Scan::Num9: camera->fov -= 0.2; break;
                case sf::Keyboard::Scan::NumpadMultiply: camera->fisheye_factor = 1.0f; break;
                case sf::Keyboard::Scan::NumpadDivide: camera->fisheye_factor = 0.0f; break;
                case sf::Keyboard::Scan::Space: s_debug_slowmo = !s_debug_slowmo; s_debug_reveal = 0; break;
                case sf::Keyboard::Scan::H: s_debug_reveal_step = (s_debug_reveal_step > 1) ? s_debug_reveal_step / 2 : 1; break; // plus lent
                case sf::Keyboard::Scan::J: s_debug_reveal_step *= 2; break;                                                     // plus rapide
                default:
                    break;
                }
            }
        }

        // --- Look à la souris (lacet = y_angle, tangage = x_angle) ---
        if (mouse_look_enabled && window.hasFocus())
        {
            const sf::Vector2i mouse_pos = sf::Mouse::getPosition(window);
            const float mouse_dx = (float)(mouse_pos.x - window_center.x);
            const float mouse_dy = (float)(mouse_pos.y - window_center.y);
            camera->y_angle += mouse_dx * mouse_sensitivity_yaw;   // lacet : gauche/droite
            camera->z_angle -= mouse_dy * mouse_sensitivity_pitch; // tangage : haut/bas
            if (camera->z_angle >  pitch_limit) camera->z_angle =  pitch_limit;
            if (camera->z_angle < -pitch_limit) camera->z_angle = -pitch_limit;
            sf::Mouse::setPosition(window_center, window); // recentre la souris
        }

        // --- Déplacement continu ZQSD relatif à l'orientation de la caméra ---
        {
            // Delta-time : rend la vitesse de déplacement indépendante du framerate.
            const auto time_now = std::chrono::high_resolution_clock::now();
            float dt = std::chrono::duration<float>(time_now - time_prev_frame).count();
            time_prev_frame = time_now;
            if (dt > 0.1f) dt = 0.1f; // borne en cas de gros à-coup / pause
            // SHIFT (gauche ou droite) : boost de déplacement x3.
            const bool speed_boost = sf::Keyboard::isKeyPressed(sf::Keyboard::Scan::LShift)
                                  || sf::Keyboard::isKeyPressed(sf::Keyboard::Scan::RShift);
            const float move = move_speed * dt * (speed_boost ? 3.0f : 1.0f);

            // Anime + fait orbiter le runner autour de l'obstacle : teste la sélection
            // directionnelle (le facing suit la vitesse), l'animation et l'occlusion.
            sprite_orbit_t += dt;
            {
                const float cxo = 64.0f, czo = 64.0f, rad = 22.0f;
                for (int k = 0; k < 4; ++k)
                {
                    if (!runners[k]) continue;
                    const float ang = sprite_orbit_t * 0.6f + (float)k * 1.5707963f;  // écartés de 90°
                    dtr_sprite_set_position(runners[k], cxo + cosf(ang) * rad, 14.0f, czo + sinf(ang) * rad);
                    dtr_sprite_set_facing(runners[k], ang + 1.5707963f);   // sens du mouvement
                }
            }
            // Avance les animations des sprites déclarés avant le rendu.
            dtr_graphical_context_update(graphical_context, dt);

            const float fwd_cos = cosf(camera->y_angle);
            const float fwd_sin = sinf(camera->y_angle);
            namespace KB = sf::Keyboard;
            // Scancodes = positions physiques (nommées d'après QWERTY) : le cluster
            // étiqueté ZQSD sur un clavier AZERTY correspond aux scancodes W/A/S/D.
            if (KB::isKeyPressed(KB::Scan::W)) { camera->x += fwd_cos * move; camera->z += fwd_sin * move; } // Z = avancer
            if (KB::isKeyPressed(KB::Scan::S)) { camera->x -= fwd_cos * move; camera->z -= fwd_sin * move; } // S = reculer
            if (KB::isKeyPressed(KB::Scan::A)) { camera->x += fwd_sin * move; camera->z -= fwd_cos * move; } // Q = pas à gauche
            if (KB::isKeyPressed(KB::Scan::D)) { camera->x -= fwd_sin * move; camera->z += fwd_cos * move; } // D = pas à droite
            if (KB::isKeyPressed(KB::Scan::R))   camera->y += move; // monter
            if (KB::isKeyPressed(KB::Scan::F))   camera->y -= move; // descendre
        }

        window.clear();
        const auto time_start_renderer{ std::chrono::high_resolution_clock::now() };

        // Suivi de terrain expérimental (résultat inutilisé : la ligne camera->y
        // reste commentée) -- logique caméra, gardée hors du moteur.
        {
            const uint32_t pos_x_i = (uint32_t)pfmodf(camera->x, (float)terrain_map.width);
            const uint32_t pos_z_i = (uint32_t)pfmodf(camera->z, (float)terrain_map.height);
            int32_t follow_base = 0;
            const DTR_TerrainVoxelColumn* follow_col = dtr_terrain_column_at(&terrain_map, 0, pos_x_i, pos_z_i, &follow_base);
            const uint32_t index_voxel = follow_col->index_start_voxel;
            const float offset_height = (float)(follow_base + (int32_t)follow_col->height_offset);
            //camera->y = fmaxf(terrain_map.voxel_pool[index_voxel].height + 20.0f + offset_height, camera->y);
        }

        // Production du flux de draw commands de la frame (pipeline moteur : terrain +
        // sprites + terminateur END). Le vrai dessin (SFML) se fait plus bas (VTC2SFML).
        dtr_graphical_context_render_frame(graphical_context, &terrain_map,
                                           (uint32_t)max_draw_commands_per_ray);


        const auto time_end_renderer{ std::chrono::high_resolution_clock::now() };
        const std::chrono::duration<double> rendering_time{ time_end_renderer - time_start_renderer };

        std::size_t nb_draw_commands = 0;
        const std::size_t reveal_limit = s_debug_slowmo ? (std::size_t)s_debug_reveal : (std::size_t)-1;
        VTC2SFML(*graphical_context, v, nb_draw_commands, reveal_limit);
        if (s_debug_slowmo)
        {
            // nb_draw_commands < reveal => on a atteint la fin (moins de commandes que le
            // plafond) => la frame est entièrement révélée, on reboucle depuis 0.
            if (nb_draw_commands < (std::size_t)s_debug_reveal)
                s_debug_reveal = 0;
            else
                s_debug_reveal += s_debug_reveal_step;
        }
        //ZBUFFERDRAW(camera, zbuffer.data(), v);
        window.draw(v);
        window.display();

        // Temps complet de la frame : tout le travail de l'itération, SFML
        // (VTC2SFML + window.draw + window.display) compris.
        const auto time_end_frame{ std::chrono::high_resolution_clock::now() };
        const std::chrono::duration<double> complete_frame_time{ time_end_frame - time_frame_start };

        std::cout << "engine : " << std::chrono::duration_cast<std::chrono::microseconds>(rendering_time).count() << " us"
                  << " | frame (SFML incl.) : " << std::chrono::duration_cast<std::chrono::microseconds>(complete_frame_time).count() << " us"
                  << " | vertices: " << v.getVertexCount()
                  << " | draw cmds: " << nb_draw_commands;
        std::cout << std::endl;

    }

	dtr_destroy_engine(engine);           // détruit le contexte -> libère les instances de sprites
	dtr_sprite_pack_destroy(sprite_pack); // puis le pack (les assets étaient empruntés)
	dtrt_free_loaded_map(&terrain_map);   // libère columns + voxel_pool alloués par dtrt_load

    return 0;
}