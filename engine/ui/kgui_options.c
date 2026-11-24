/* kgui — options screen generated from setting descriptions.
 *
 *   scroll #options .options
 *     box .options-section            one per category, first-appearance order
 *       text .options-header
 *       box .options-row #row.<key>   one per setting
 *         text .options-label
 *         control #opt.<key> .options-control (+ .options-toggle/-slider/-enum)
 *
 * Toggle and enum controls are buttons whose children are the value labels
 * (Off/On, or the enum names); only the current one is visible. The state
 * lives in the tree, so a generated screen serializes like any other UI. */
#include "kgui_internal.h"

#include <stdio.h>

static void label(KlyGuiBuilder *b, const char *text) {
    if (text && text[0] == '@') {
        kly_gui_b_text(b, NULL);
        kly_gui_b_loc(b, text + 1);
    } else {
        kly_gui_b_text(b, text ? text : "");
    }
}

static void choices(KlyGuiBuilder *b, const char *const *names, uint32_t count, uint32_t current) {
    for (uint32_t i = 0; i < count; ++i) {
        label(b, names[i]);
        if (i != current) kly_gui_b_flags(b, KLY_GUI_HIDDEN);
    }
}

static void mark_setting(KlyGuiBuilder *b, const KlyGuiSettingDesc *d, double value) {
    KlyGuiSetting *st = kly_ensure_id(b->ctx->ecs, b->last, KlyGuiSetting__kly_type);
    kly_free(st->key);
    st->key = kly_strdup(d->key);
    st->value = value;
}

KlyEntity kly_gui_build_options(KlyGuiCtx *ctx, KlyEntity parent, const KlyGuiSettingDesc *settings, uint32_t count) {
    KlyGuiBuilder b;
    kly_gui_build_begin(&b, ctx, parent);
    kly_gui_b_open(&b, KLY_GUI_SCROLL, "options");
    kly_gui_b_class(&b, "options");
    KlyVec(const char *) cats = { 0 };
    for (uint32_t i = 0; i < count; ++i) {
        const char *c = settings[i].category ? settings[i].category : "";
        bool seen = false;
        for (uint32_t k = 0; k < cats.len && !seen; ++k) seen = strcmp(cats.data[k], c) == 0;
        if (!seen) kly_vec_push(&cats, c);
    }
    char id[192];
    for (uint32_t ci = 0; ci < cats.len; ++ci) {
        kly_gui_b_open(&b, KLY_GUI_BOX, NULL);
        kly_gui_b_class(&b, "options-section");
        if (cats.data[ci][0]) {
            label(&b, cats.data[ci]);
            kly_gui_b_class(&b, "options-header");
        }
        for (uint32_t i = 0; i < count; ++i) {
            const KlyGuiSettingDesc *d = &settings[i];
            if (strcmp(d->category ? d->category : "", cats.data[ci]) != 0) continue;
            snprintf(id, sizeof id, "row.%s", d->key);
            kly_gui_b_open(&b, KLY_GUI_BOX, id);
            kly_gui_b_class(&b, "options-row");
            kly_gui_b_prop(&b, "direction", "row");
            kly_gui_b_prop(&b, "align-items", "center");
            label(&b, d->label ? d->label : d->key);
            kly_gui_b_class(&b, "options-label");
            kly_gui_b_prop(&b, "grow", "1");
            snprintf(id, sizeof id, "opt.%s", d->key);
            switch (d->type) {
            case KLY_GUI_SETTING_BOOL: {
                static const char *const onoff[] = { "@options.off", "@options.on" };
                uint32_t v = d->value != 0;
                kly_gui_b_button(&b, id, NULL);
                kly_gui_b_class(&b, "options-control options-toggle");
                kly_gui_b_flags(&b, KLY_GUI_TOGGLE | (v ? KLY_GUI_CHECKED : 0));
                mark_setting(&b, d, v);
                choices(&b, onoff, 2, v);
                kly_gui_b_close(&b);
                break;
            }
            case KLY_GUI_SETTING_INT:
            case KLY_GUI_SETTING_FLOAT: {
                float step = (float)d->step;
                if (d->type == KLY_GUI_SETTING_INT && step < 1) step = 1;
                kly_gui_b_slider(&b, id, (float)d->min, (float)d->max, (float)d->value, step);
                kly_gui_b_class(&b, "options-control options-slider");
                mark_setting(&b, d, d->value);
                break;
            }
            case KLY_GUI_SETTING_ENUM: {
                uint32_t v = d->enum_count ? KLY_MIN((uint32_t)(d->value < 0 ? 0 : d->value), d->enum_count - 1) : 0;
                kly_gui_b_button(&b, id, NULL);
                kly_gui_b_class(&b, "options-control options-enum");
                mark_setting(&b, d, v);
                choices(&b, d->enum_names, d->enum_count, v);
                kly_gui_b_close(&b);
                break;
            }
            }
            kly_gui_b_close(&b);
        }
        kly_gui_b_close(&b);
    }
    kly_vec_free(&cats);
    kly_gui_b_close(&b);
    return kly_gui_build_end(&b);
}

void gui_setting_changed(KlyGuiCtx *ctx, NodeRt *n, double value) {
    KlyGuiSetting *st = kly_get_mut_id(ctx->ecs, n->e, KlyGuiSetting__kly_type);
    if (!st) return;
    if (n->kind == KLY_GUI_BUTTON) {
        if (n->child_count == 0) return;
        if (isnan(value)) value = (double)(((uint32_t)st->value + 1) % n->child_count); /* enum: cycle */
        uint32_t i = 0;
        for (NodeRt *c = gui_at(ctx, n->first); c; c = gui_at(ctx, c->next), ++i)
            kly_gui_set_flags(ctx, c->e, KLY_GUI_HIDDEN, i != (uint32_t)value);
    }
    st = kly_get_mut_id(ctx->ecs, n->e, KlyGuiSetting__kly_type);
    st->value = value;
    gui_push_event(ctx, KLY_GUI_EV_SETTING, n->e, st->key ? gui_intern_c(ctx, st->key) : NULL, value);
}
