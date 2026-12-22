/*
 * The Fonts page of the Settings window: interface and code font and size, shown at once in every window.
 * Save keeps them, Cancel puts the old ones back.
 *
 * See COPYING for license details
 */

#include "fonts_ui.h"

#include "e9ui_scroll.h"
#include "e9ui_text.h"

#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "debugger.h"
#include "fonts.h"
#include "settings.h"

#define FONTS_UI_LABEL_W 110
#define FONTS_UI_ROW_W 600
#define FONTS_UI_FILE_VALUE "*file"

typedef struct fonts_ui_group {
    fonts_role_t role;
    e9ui_component_t *fontSelect;
    e9ui_component_t *fileSelect;
    char fileText[FONTS_SPEC_MAX];  /* the font file box, kept over a rebuild of the page */
    char message[FONTS_SPEC_MAX + 128];
    e9ui_component_t *messageText;
} fonts_ui_group_t;

static struct {
    e9ui_component_t *modal;
    fonts_ui_group_t groups[fonts_role_count];
    int building;
    int applyPending;
} fonts_ui;

int
fonts_ui_isOpen(void)
{
    return fonts_ui.modal != NULL;
}

static void
fonts_ui_close(void)
{
    if (!fonts_ui.modal) {
        return;
    }
    e9ui_setHidden(fonts_ui.modal, 1);
    if (!e9ui->pendingRemove) {
        e9ui->pendingRemove = fonts_ui.modal;
    }
    fonts_ui.modal = NULL;
    fonts_ui.applyPending = 0;
    for (int i = 0; i < fonts_role_count; ++i) {
        fonts_ui.groups[i].fontSelect = NULL;
        fonts_ui.groups[i].fileSelect = NULL;
        fonts_ui.groups[i].messageText = NULL;
    }
    /* the Settings window behind was laid out for the fonts before */
    settings_requestRebuild();
}

void
fonts_ui_cancel(void)
{
    if (!fonts_ui.modal) {
        return;
    }
    int changed = fonts_ui.applyPending;
    if (fonts_revert() || changed) {
        fonts_apply();
    }
    fonts_ui_close();
}

static void
fonts_ui_closed(e9ui_component_t *modal, void *user)
{
    (void)modal;
    (void)user;
    fonts_ui_cancel();
}

static void
fonts_ui_cancelClicked(e9ui_context_t *ctx, void *user)
{
    (void)ctx;
    (void)user;
    fonts_ui_cancel();
}

static void
fonts_ui_saveClicked(e9ui_context_t *ctx, void *user)
{
    (void)ctx;
    (void)user;
    if (fonts_ui.applyPending) {
        fonts_apply();
    }
    fonts_commit();
    config_saveConfig();
    fonts_ui_close();
    e9ui_showTransientMessage("FONTS SAVED");
}

static void
fonts_ui_defaultsClicked(e9ui_context_t *ctx, void *user)
{
    (void)ctx;
    (void)user;
    fonts_resetConfig();
    for (int i = 0; i < fonts_role_count; ++i) {
        fonts_ui.groups[i].fileText[0] = '\0';
        fonts_ui.groups[i].message[0] = '\0';
    }
    fonts_ui.applyPending = 1;
}

static void
fonts_ui_setMessage(fonts_ui_group_t *group, const char *text)
{
    snprintf(group->message, sizeof(group->message), "%s", text);
    if (group->messageText) {
        e9ui_text_setText(group->messageText, group->message[0] ? group->message : " ");
    }
}

static void
fonts_ui_change(fonts_ui_group_t *group, const char *spec, int size)
{
    char err[FONTS_SPEC_MAX + 128];
    if (!fonts_set(group->role, spec, size, err, sizeof(err))) {
        fonts_ui_setMessage(group, err);
        return;
    }
    fonts_ui_setMessage(group, "");
    fonts_ui.applyPending = 1;
}

static void
fonts_ui_fontChanged(e9ui_context_t *ctx, e9ui_component_t *comp, const char *value, void *user)
{
    (void)ctx;
    (void)comp;
    fonts_ui_group_t *group = (fonts_ui_group_t *)user;
    if (fonts_ui.building || !value) {
        return;
    }
    if (strcmp(value, FONTS_UI_FILE_VALUE) == 0) {
        if (group->fileText[0]) {
            fonts_ui_change(group, group->fileText, fonts_get(group->role)->size);
        } else {
            fonts_ui_setMessage(group, "Pick the file with the ... button below");
        }
        return;
    }
    fonts_ui_change(group, value, fonts_get(group->role)->size);
}

static void
fonts_ui_fileChanged(e9ui_context_t *ctx, e9ui_component_t *comp, const char *text, void *user)
{
    (void)ctx;
    (void)comp;
    fonts_ui_group_t *group = (fonts_ui_group_t *)user;
    if (fonts_ui.building) {
        return;
    }
    snprintf(group->fileText, sizeof(group->fileText), "%s", text ? text : "");
    if (group->fileText[0]) {
        fonts_ui_change(group, group->fileText, fonts_get(group->role)->size);
    } else {
        fonts_ui_setMessage(group, "");
        if (fonts_isFile(fonts_get(group->role)->spec)) {
            fonts_ui_change(group, "", fonts_get(group->role)->size);
        }
    }
}

static void
fonts_ui_sizeChanged(e9ui_context_t *ctx, e9ui_component_t *comp, const char *value, void *user)
{
    (void)ctx;
    (void)comp;
    fonts_ui_group_t *group = (fonts_ui_group_t *)user;
    if (fonts_ui.building || !value) {
        return;
    }
    fonts_ui_change(group, fonts_get(group->role)->spec, atoi(value));
}

/* A line drawn in the code font, as the code panels are. */
static TTF_Font *
fonts_ui_codeFont(e9ui_context_t *ctx)
{
    return e9ui->theme.text.code ? e9ui->theme.text.code : ctx->font;
}

static const char *const fonts_ui_codeSample[] = {
    "00C0F2A4  move.w  #$8020,$dff096   ; 0O 1lI",
    "00C0F2AC  0123 4567 89AB CDEF 0011 2233 4455 6677",
};
#define FONTS_UI_SAMPLE_LINES ((int)(sizeof(fonts_ui_codeSample) / sizeof(fonts_ui_codeSample[0])))

static int
fonts_ui_samplePreferredHeight(e9ui_component_t *self, e9ui_context_t *ctx, int availW)
{
    (void)self;
    (void)availW;
    TTF_Font *font = fonts_ui_codeFont(ctx);
    return (font ? TTF_FontHeight(font) : 16) * FONTS_UI_SAMPLE_LINES + e9ui_scale_px(ctx, 12);
}

static void
fonts_ui_sampleLayout(e9ui_component_t *self, e9ui_context_t *ctx, e9ui_rect_t bounds)
{
    (void)ctx;
    self->bounds = bounds;
}

static void
fonts_ui_sampleRender(e9ui_component_t *self, e9ui_context_t *ctx)
{
    TTF_Font *font = fonts_ui_codeFont(ctx);
    if (!font) {
        return;
    }
    SDL_Rect area = { self->bounds.x, self->bounds.y, self->bounds.w, self->bounds.h };
    SDL_SetRenderDrawColor(ctx->renderer, 20, 20, 20, 255);
    SDL_RenderFillRect(ctx->renderer, &area);
    SDL_SetRenderDrawColor(ctx->renderer, 70, 70, 70, 255);
    SDL_RenderDrawRect(ctx->renderer, &area);
    int pad = e9ui_scale_px(ctx, 6);
    SDL_Color color = { 220, 220, 220, 255 };
    for (int i = 0; i < FONTS_UI_SAMPLE_LINES; ++i) {
        int w = 0;
        int h = 0;
        SDL_Texture *tex = e9ui_text_cache_getText(ctx->renderer, font, fonts_ui_codeSample[i], color, &w, &h);
        if (!tex) {
            continue;
        }
        SDL_Rect src = { 0, 0, w, h };
        if (src.w > area.w - pad * 2) {
            src.w = area.w - pad * 2;
        }
        if (src.w > 0) {
            SDL_Rect dst = { area.x + pad, area.y + pad + i * TTF_FontHeight(font), src.w, h };
            SDL_RenderCopy(ctx->renderer, tex, &src, &dst);
        }
    }
}

static e9ui_component_t *
fonts_ui_makeSample(void)
{
    e9ui_component_t *c = (e9ui_component_t *)alloc_calloc(1, sizeof(*c));
    if (!c) {
        return NULL;
    }
    c->name = "fonts_ui_sample";
    c->preferredHeight = fonts_ui_samplePreferredHeight;
    c->layout = fonts_ui_sampleLayout;
    c->render = fonts_ui_sampleRender;
    return c;
}

static void
fonts_ui_addText(e9ui_component_t *stack, const char *text, int bold, SDL_Color color)
{
    e9ui_component_t *comp = e9ui_text_make(text);
    e9ui_text_setBold(comp, bold);
    e9ui_text_setColor(comp, color);
    e9ui_stack_addFixed(stack, comp);
}

static void
fonts_ui_addGroup(e9ui_component_t *stack, fonts_ui_group_t *group, const char *title, const char *about)
{
    static const char *extensions[] = { "*.ttf", "*.otf", "*.ttc" };
    static char sizeText[FONTS_SIZE_MAX - FONTS_SIZE_MIN + 1][24];
    static char sizeValue[FONTS_SIZE_MAX - FONTS_SIZE_MIN + 1][8];
    const fonts_setting_t *setting = fonts_get(group->role);
    int isFile = fonts_isFile(setting->spec);

    fonts_ui_addText(stack, title, 1, (SDL_Color){235, 235, 235, 255});
    fonts_ui_addText(stack, about, 0, (SDL_Color){150, 150, 150, 255});
    e9ui_stack_addFixed(stack, e9ui_vspacer_make(8));

    fonts_choice_t choices[FONTS_CHOICES_MAX];
    e9ui_select_option_t options[FONTS_CHOICES_MAX + 1];
    int count = fonts_listChoices(group->role, choices, FONTS_CHOICES_MAX);
    for (int i = 0; i < count; ++i) {
        options[i].value = choices[i].id;
        options[i].label = choices[i].label;
    }
    options[count].value = FONTS_UI_FILE_VALUE;
    options[count].label = "Font file...";
    count++;
    group->fontSelect = e9ui_labeled_select_make("FONT", FONTS_UI_LABEL_W, FONTS_UI_ROW_W, options, count,
                                                 isFile ? FONTS_UI_FILE_VALUE : setting->spec,
                                                 fonts_ui_fontChanged, group);
    e9ui_stack_addFixed(stack, group->fontSelect);
    e9ui_stack_addFixed(stack, e9ui_vspacer_make(6));

    group->fileSelect = e9ui_fileSelect_make("FONT FILE", FONTS_UI_LABEL_W, FONTS_UI_ROW_W, "...", extensions, 3,
                                             E9UI_FILESELECT_FILE);
    e9ui_fileSelect_setAllowEmpty(group->fileSelect, 1);
    e9ui_fileSelect_setText(group->fileSelect, group->fileText);
    e9ui_fileSelect_setOnChange(group->fileSelect, fonts_ui_fileChanged, group);
    e9ui_stack_addFixed(stack, group->fileSelect);
    e9ui_stack_addFixed(stack, e9ui_vspacer_make(6));

    e9ui_select_option_t sizes[FONTS_SIZE_MAX - FONTS_SIZE_MIN + 1];
    char current[8];
    int sizeCount = 0;
    for (int size = FONTS_SIZE_MIN; size <= FONTS_SIZE_MAX; ++size, ++sizeCount) {
        snprintf(sizeValue[sizeCount], sizeof(sizeValue[0]), "%d", size);
        snprintf(sizeText[sizeCount], sizeof(sizeText[0]), size == FONTS_SIZE_DEFAULT ? "%d (default)" : "%d", size);
        sizes[sizeCount].value = sizeValue[sizeCount];
        sizes[sizeCount].label = sizeText[sizeCount];
    }
    snprintf(current, sizeof(current), "%d", setting->size);
    e9ui_stack_addFixed(stack, e9ui_labeled_select_make("SIZE", FONTS_UI_LABEL_W, FONTS_UI_ROW_W, sizes, sizeCount,
                                                        current, fonts_ui_sizeChanged, group));
    e9ui_stack_addFixed(stack, e9ui_vspacer_make(4));
    group->messageText = e9ui_text_make(group->message[0] ? group->message : " ");
    e9ui_text_setColor(group->messageText, (SDL_Color){240, 150, 90, 255});
    e9ui_stack_addFixed(stack, group->messageText);
}

static void
fonts_ui_build(e9ui_context_t *ctx)
{
    fonts_ui.building = 1;
    e9ui_component_t *stack = e9ui_stack_makeVertical();
    e9ui_stack_addFixed(stack, e9ui_vspacer_make(16));
    fonts_ui_addGroup(stack, &fonts_ui.groups[fonts_role_ui], "INTERFACE",
                      "Buttons, menus, titles, tooltips, status bar, tool windows");
    e9ui_stack_addFixed(stack, e9ui_vspacer_make(12));
    fonts_ui_addGroup(stack, &fonts_ui.groups[fonts_role_code], "CODE (MONOSPACED FONTS ONLY)",
                      "Source, disassembly, memory, registers, stack, console");
    e9ui_stack_addFixed(stack, fonts_ui_makeSample());
    /* room to scroll past the buttons */
    e9ui_stack_addFixed(stack, e9ui_vspacer_make(64));
    e9ui_component_t *center = e9ui_center_make(stack);
    e9ui_center_setSize(center, FONTS_UI_ROW_W + 40, 0);
    e9ui_component_t *scroll = e9ui_scroll_make(center);

    e9ui_component_t *btnSave = e9ui_button_make("Save", fonts_ui_saveClicked, NULL);
    e9ui_component_t *btnDefaults = e9ui_button_make("Defaults", fonts_ui_defaultsClicked, NULL);
    e9ui_component_t *btnCancel = e9ui_button_make("Cancel", fonts_ui_cancelClicked, NULL);
    e9ui_button_setTheme(btnSave, e9ui_theme_button_preset_green());
    e9ui_button_setTheme(btnCancel, e9ui_theme_button_preset_red());
    e9ui_component_t *footer = e9ui_flow_make();
    e9ui_flow_setPadding(footer, 0);
    e9ui_flow_setSpacing(footer, 8);
    e9ui_flow_setWrap(footer, 0);
    e9ui_flow_add(footer, btnSave);
    e9ui_flow_add(footer, btnDefaults);
    e9ui_flow_add(footer, btnCancel);

    e9ui_component_t *overlay = e9ui_overlay_make(scroll, footer);
    e9ui_overlay_setAnchor(overlay, e9ui_anchor_bottom_right);
    e9ui_overlay_setMargin(overlay, 12);
    e9ui_modal_setBodyChild(fonts_ui.modal, overlay, ctx);
    fonts_ui.building = 0;
}

void
fonts_ui_poll(e9ui_context_t *ctx)
{
    if (!fonts_ui.modal || !fonts_ui.applyPending) {
        return;
    }
    fonts_ui.applyPending = 0;
    fonts_apply();
    fonts_ui_build(ctx);
}

void
fonts_ui_open(e9ui_context_t *ctx, void *user)
{
    (void)user;
    if (!ctx || fonts_ui.modal) {
        return;
    }
    int margin = e9ui_scale_px(ctx, 32);
    e9ui_rect_t rect = { margin, margin, ctx->winW - margin * 2, ctx->winH - margin * 2 };
    if (rect.w < 1) {
        rect.w = 1;
    }
    if (rect.h < 1) {
        rect.h = 1;
    }
    memset(&fonts_ui, 0, sizeof(fonts_ui));
    for (int i = 0; i < fonts_role_count; ++i) {
        fonts_ui.groups[i].role = (fonts_role_t)i;
        const fonts_setting_t *setting = fonts_get((fonts_role_t)i);
        if (fonts_isFile(setting->spec)) {
            snprintf(fonts_ui.groups[i].fileText, sizeof(fonts_ui.groups[i].fileText), "%s",
                     setting->spec);
        }
    }
    fonts_ui.modal = e9ui_modal_show(ctx, "Fonts", rect, fonts_ui_closed, NULL);
    if (fonts_ui.modal) {
        fonts_ui_build(ctx);
    }
}

void
fonts_ui_shutdown(void)
{
    memset(&fonts_ui, 0, sizeof(fonts_ui));
}
