/* Editor tests: the shell driven headlessly (events in, pixels out). */
#include "test_editor_util.h"

#include "kly/ecs.h"
#include "kly/world.h"

/* Accent of the built-in dark theme (editor_theme.kstyle). */
#define ACCENT 0xff8a2aff

KLY_TEST(editor_welcome_screen_renders) {
    EdT t;
    edt_init(&t, "welcome", 1280, 720, true);
    KLY_REQUIRE(t.ed != NULL);
    edt_frames(&t, 3);
    KlyEditorRect title;
    KLY_REQUIRE(kly_editor_ui_find(t.ed, "welcome.title", &title));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "Create Project", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "Open Project", NULL));
    KLY_EXPECT(kly_editor_ui_find(t.ed, "First Person", NULL));
    if (t.px) {
        /* The title is drawn in the accent colour, and text was rasterised. */
        KLY_EXPECT(edt_count(&t, title.x, title.y, title.w, title.h, ACCENT, 40) > 50);
        KLY_EXPECT(edt_ink(&t, title.x, title.y, title.w, title.h, 60) > 100);
        edt_shot(&t, "welcome");
    }
    edt_fini(&t);
}
