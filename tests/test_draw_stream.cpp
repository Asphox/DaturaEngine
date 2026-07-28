// test_draw_stream.cpp - unit tests for the draw-command buffer termination and the
// C-boundary NULL guards (dtr.cpp / dtr_graphical_context.cpp), fixes of 2026-07-28.
//
// Coverage:
//   - the command stream is ALWAYS terminated in bounds: END right after the last command
//     when it fits, END at index 0 (frame dropped) when the buffer saturates;
//   - claim reserves the final slot for that terminator (claim of the whole capacity fails);
//   - the public C entry points tolerate NULL handles / NULL out-params without crashing.

#include "doctest.h"

#include <cstdint>

#include "dtr.h"
#include "dtr_draw_command.h"

namespace {

DTR_DrawCommand* buffer_of(DTR_GraphicalContext* gc)
{
    return dtr_graphical_context_get_draw_command_buffer(gc);
}

} // namespace


TEST_CASE("draw stream: render terminates the stream in bounds")
{
    DTR_Engine* engine = dtr_create_engine();
    REQUIRE(engine != nullptr);
    DTR_GraphicalContext* gc = dtr_engine_get_graphical_context(engine);
    REQUIRE(gc != nullptr);

    dtr_graphical_context_set_max_nb_draw_commands(gc, 8);

    SUBCASE("empty frame -> END at index 0")
    {
        dtr_graphical_context_clear(gc);
        // No terrain (NULL map, guarded) and no sprites: the pipeline emits nothing.
        dtr_graphical_context_render_frame(gc, nullptr, 4);
        CHECK((int)buffer_of(gc)[0].type == (int)DTR_DCT_END);
    }

    SUBCASE("saturated frame is dropped but still terminated (no OOB)")
    {
        dtr_graphical_context_clear(gc);
        // Push the claim counter past capacity, as a runaway renderer would.
        uint32_t start = 0;
        for (int i = 0; i < 32; ++i)
            dtr_graphical_context_claim_draw_commands(gc, 4, &start);
        // terminate_stream must fall back to index 0 rather than leave the stream open.
        dtr_graphical_context_render_frame(gc, nullptr, 4);
        CHECK((int)buffer_of(gc)[0].type == (int)DTR_DCT_END);
    }

    dtr_destroy_engine(engine);
}

TEST_CASE("draw stream: claim reserves the final slot for the terminator")
{
    DTR_Engine* engine = dtr_create_engine();
    REQUIRE(engine != nullptr);
    DTR_GraphicalContext* gc = dtr_engine_get_graphical_context(engine);
    REQUIRE(gc != nullptr);

    constexpr uint32_t CAP = 8;
    dtr_graphical_context_set_max_nb_draw_commands(gc, CAP);
    dtr_graphical_context_clear(gc);

    uint32_t start = 0xFFFFFFFFu;
    // Claiming the whole capacity must fail: the last slot is reserved for END.
    CHECK(dtr_graphical_context_claim_draw_commands(gc, CAP, &start) != DTR_ESuccess);

    dtr_graphical_context_clear(gc);
    // Claiming capacity-1 must succeed, at index 0.
    start = 0xFFFFFFFFu;
    CHECK(dtr_graphical_context_claim_draw_commands(gc, CAP - 1, &start) == DTR_ESuccess);
    CHECK(start == 0u);
    // A further claim now overflows the reserved boundary and must fail.
    CHECK(dtr_graphical_context_claim_draw_commands(gc, 1, &start) != DTR_ESuccess);

    dtr_destroy_engine(engine);
}

TEST_CASE("C API: NULL handles and out-params are tolerated (no crash)")
{
    // None of these may dereference NULL. Reaching the end is the pass condition.
    dtr_graphical_context_set_graphical_pipeline(nullptr, nullptr);
    dtr_graphical_context_render_frame(nullptr, nullptr, 0);

    uint16_t w = 123, h = 45;
    dtr_graphical_context_get_render_resolution(nullptr, &w, &h);

    DTR_Engine* engine = dtr_create_engine();
    REQUIRE(engine != nullptr);
    DTR_GraphicalContext* gc = dtr_engine_get_graphical_context(engine);
    REQUIRE(gc != nullptr);

    // Valid context, but NULL out-params must not be written through.
    dtr_graphical_context_get_render_resolution(gc, nullptr, nullptr);
    // Valid context, NULL pipeline must be a no-op (not a deref of *pipeline).
    dtr_graphical_context_set_graphical_pipeline(gc, nullptr);
    // Valid context, NULL terrain map: terrain stage skipped, stream still terminated.
    dtr_graphical_context_set_max_nb_draw_commands(gc, 8);
    dtr_graphical_context_clear(gc);
    dtr_graphical_context_render_frame(gc, nullptr, 4);
    CHECK((int)dtr_graphical_context_get_draw_command_buffer(gc)[0].type == (int)DTR_DCT_END);

    dtr_destroy_engine(engine);
    CHECK(true);
}
