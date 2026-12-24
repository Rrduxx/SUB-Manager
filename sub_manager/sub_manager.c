// SubGHz Manager - Dateimanager fuer .sub Dateien auf dem Flipper Zero
// Funktionen: Kopieren, Ausschneiden, Einfuegen, Duplizieren, Umbenennen, Loeschen

#include <furi.h>
#include <gui/gui.h>
#include <gui/view_dispatcher.h>
#include <gui/modules/submenu.h>
#include <gui/modules/text_input.h>
#include <gui/modules/popup.h>
#include <storage/storage.h>
#include <stdlib.h>
#include <string.h>

#define ROOT_DIR    "/ext/subghz"
#define MAX_ENTRIES 100
#define NAME_LEN    64
#define EXT         ".sub"

#define IDX_PASTE 10000
#define IDX_UP    10001

typedef enum {
    ViewList,
    ViewActions,
    ViewConfirm,
    ViewRename,
    ViewPopup,
} ViewId;

typedef enum {
    ActCopy,
    ActCut,
    ActDuplicate,
    ActRename,
    ActDelete,
} Action;

typedef enum {
    EvtPopupDone = 1,
} AppEvent;

typedef struct {
    char name[NAME_LEN]; // Dateiname
    char label[NAME_LEN + 4]; // Anzeige im Menue (muss persistent bleiben)
    bool is_dir;
} Entry;

typedef struct {
    Gui* gui;
    Storage* storage;
    ViewDispatcher* vd;
    Submenu* list;
    Submenu* actions;
    Submenu* confirm;
    TextInput* rename;
    Popup* popup;

    ViewId current;
    FuriString* cwd; // aktueller Ordner
    FuriString* selected; // ausgewaehlter Dateiname (mit .sub)
    FuriString* clip; // Zwischenablage: voller Pfad
    bool clip_cut;
    char paste_label[NAME_LEN + 16];
    char rename_buf[NAME_LEN];

    Entry entries[MAX_ENTRIES];
    size_t count;
} App;

// ---------- Hilfsfunktionen ----------

static void list_cb(void* ctx, uint32_t index);

static bool has_sub_ext(const char* name) {
    size_t len = strlen(name);
    size_t elen = strlen(EXT);
    return len > elen && strcmp(name + len - elen, EXT) == 0;
}

static bool at_root(App* app) {
    return furi_string_equal_str(app->cwd, ROOT_DIR);
}

static const char* base_name(const char* path) {
    const char* s = strrchr(path, '/');
    return s ? s + 1 : path;
}

static int entry_cmp(const void* a, const void* b) {
    const Entry* x = a;
    const Entry* y = b;
    if(x->is_dir != y->is_dir) return x->is_dir ? -1 : 1;
    return strcmp(x->name, y->name);
}

// Baut einen freien Pfad: dir/stem.sub, dir/stem_copy.sub, dir/stem_copy2.sub ...
static void make_unique_path(App* app, FuriString* out, const char* stem) {
    furi_string_printf(out, "%s/%s%s", furi_string_get_cstr(app->cwd), stem, EXT);
    int n = 0;
    while(storage_common_exists(app->storage, furi_string_get_cstr(out))) {
        n++;
        if(n == 1) {
            furi_string_printf(out, "%s/%s_copy%s", furi_string_get_cstr(app->cwd), stem, EXT);
        } else {
            furi_string_printf(
                out, "%s/%s_copy%d%s", furi_string_get_cstr(app->cwd), stem, n, EXT);
        }
        if(n > 999) break;
    }
}

// Dateiname ohne ".sub" in buf schreiben
static void stem_of(const char* filename, char* buf, size_t size) {
    strlcpy(buf, filename, size);
    size_t len = strlen(buf);
    size_t elen = strlen(EXT);
    if(len > elen && strcmp(buf + len - elen, EXT) == 0) buf[len - elen] = '\0';
}

static void reload_list(App* app) {
    submenu_reset(app->list);
    submenu_set_header(app->list, furi_string_get_cstr(app->cwd));

    if(!furi_string_empty(app->clip)) {
        snprintf(
            app->paste_label,
            sizeof(app->paste_label),
            "[Einfuegen: %s%s]",
            base_name(furi_string_get_cstr(app->clip)),
            app->clip_cut ? " (verschieben)" : "");
        submenu_add_item(app->list, app->paste_label, IDX_PASTE, list_cb, app);
    }
    if(!at_root(app)) {
        submenu_add_item(app->list, "..", IDX_UP, list_cb, app);
    }

    app->count = 0;
    File* dir = storage_file_alloc(app->storage);
    if(storage_dir_open(dir, furi_string_get_cstr(app->cwd))) {
        FileInfo info;
        char name[NAME_LEN];
        while(app->count < MAX_ENTRIES && storage_dir_read(dir, &info, name, sizeof(name))) {
            bool is_dir = file_info_is_dir(&info);
            if(!is_dir && !has_sub_ext(name)) continue;
            Entry* e = &app->entries[app->count++];
            strlcpy(e->name, name, NAME_LEN);
            e->is_dir = is_dir;
        }
    }
    storage_dir_close(dir);
    storage_file_free(dir);

    qsort(app->entries, app->count, sizeof(Entry), entry_cmp);
    for(size_t i = 0; i < app->count; i++) {
        Entry* e = &app->entries[i];
        snprintf(e->label, sizeof(e->label), e->is_dir ? "/%s" : "%s", e->name);
        submenu_add_item(app->list, e->label, i, list_cb, app);
    }
}

static void goto_view(App* app, ViewId id) {
    app->current = id;
    view_dispatcher_switch_to_view(app->vd, id);
}

static void popup_done_cb(void* ctx) {
    App* app = ctx;
    view_dispatcher_send_custom_event(app->vd, EvtPopupDone);
}

static void show_msg(App* app, const char* header, const char* text) {
    popup_reset(app->popup);
    popup_set_header(app->popup, header, 64, 18, AlignCenter, AlignCenter);
    popup_set_text(app->popup, text, 64, 38, AlignCenter, AlignCenter);
    popup_set_timeout(app->popup, 1500);
    popup_enable_timeout(app->popup);
    popup_set_callback(app->popup, popup_done_cb);
    popup_set_context(app->popup, app);
    goto_view(app, ViewPopup);
}

// ---------- Aktionen ----------

static void do_paste(App* app) {
    const char* src = furi_string_get_cstr(app->clip);
    if(!storage_common_exists(app->storage, src)) {
        furi_string_reset(app->clip);
        show_msg(app, "Fehler", "Quelle nicht mehr da");
        return;
    }

    FuriString* plain = furi_string_alloc_printf(
        "%s/%s", furi_string_get_cstr(app->cwd), base_name(src));
    if(app->clip_cut && furi_string_equal_str(plain, src)) {
        furi_string_free(plain);
        show_msg(app, "Info", "Schon in diesem Ordner");
        return;
    }
    furi_string_free(plain);

    char stem[NAME_LEN];
    stem_of(base_name(src), stem, sizeof(stem));
    FuriString* dst = furi_string_alloc();
    make_unique_path(app, dst, stem);

    FS_Error err;
    if(app->clip_cut) {
        err = storage_common_rename(app->storage, src, furi_string_get_cstr(dst));
    } else {
        err = storage_common_copy(app->storage, src, furi_string_get_cstr(dst));
    }
    furi_string_free(dst);

    if(err == FSE_OK) {
        if(app->clip_cut) furi_string_reset(app->clip);
        show_msg(app, "OK", app->clip_cut ? "Verschoben" : "Eingefuegt");
    } else {
        show_msg(app, "Fehler", filesystem_api_error_get_desc(err));
    }
}

static void do_duplicate(App* app) {
    FuriString* src = furi_string_alloc_printf(
        "%s/%s", furi_string_get_cstr(app->cwd), furi_string_get_cstr(app->selected));
    char stem[NAME_LEN];
    stem_of(furi_string_get_cstr(app->selected), stem, sizeof(stem));
    FuriString* dst = furi_string_alloc();
    // Beim Duplizieren immer eine _copy-Variante erzeugen
    make_unique_path(app, dst, stem);
    FS_Error err =
        storage_common_copy(app->storage, furi_string_get_cstr(src), furi_string_get_cstr(dst));
    furi_string_free(src);
    furi_string_free(dst);
    if(err == FSE_OK) {
        show_msg(app, "OK", "Dupliziert");
    } else {
        show_msg(app, "Fehler", filesystem_api_error_get_desc(err));
    }
}

static void do_delete(App* app) {
    FuriString* path = furi_string_alloc_printf(
        "%s/%s", furi_string_get_cstr(app->cwd), furi_string_get_cstr(app->selected));
    bool ok = storage_simply_remove(app->storage, furi_string_get_cstr(path));
    // Liegt die geloeschte Datei in der Zwischenablage, diese leeren
    if(furi_string_equal(app->clip, path)) furi_string_reset(app->clip);
    furi_string_free(path);
    show_msg(app, ok ? "OK" : "Fehler", ok ? "Geloescht" : "Loeschen fehlgeschlagen");
}

// ---------- Callbacks ----------

static void list_cb(void* ctx, uint32_t index) {
    App* app = ctx;
    if(index == IDX_PASTE) {
        do_paste(app);
    } else if(index == IDX_UP) {
        size_t pos = furi_string_search_rchar(app->cwd, '/');
        if(pos != FURI_STRING_FAILURE) furi_string_left(app->cwd, pos);
        reload_list(app);
    } else if(index < app->count) {
        Entry* e = &app->entries[index];
        if(e->is_dir) {
            furi_string_cat_printf(app->cwd, "/%s", e->name);
            reload_list(app);
        } else {
            furi_string_set_str(app->selected, e->name);
            goto_view(app, ViewActions);
        }
    }
}

static void actions_cb(void* ctx, uint32_t index) {
    App* app = ctx;
    switch(index) {
    case ActCopy:
    case ActCut:
        furi_string_printf(
            app->clip, "%s/%s", furi_string_get_cstr(app->cwd), furi_string_get_cstr(app->selected));
        app->clip_cut = (index == ActCut);
        show_msg(app, "OK", index == ActCut ? "Ausgeschnitten" : "Kopiert");
        break;
    case ActDuplicate:
        do_duplicate(app);
        break;
    case ActDelete:
        goto_view(app, ViewConfirm);
        break;
    }
}

static void confirm_cb(void* ctx, uint32_t index) {
    App* app = ctx;
    if(index == 1) {
        do_delete(app);
    } else {
        goto_view(app, ViewActions);
    }
}

static void rename_done_cb(void* ctx) {
    App* app = ctx;
    if(strlen(app->rename_buf) == 0 || strchr(app->rename_buf, '/')) {
        show_msg(app, "Fehler", "Ungueltiger Name");
        return;
    }
    FuriString* src = furi_string_alloc_printf(
        "%s/%s", furi_string_get_cstr(app->cwd), furi_string_get_cstr(app->selected));
    FuriString* dst = furi_string_alloc_printf(
        "%s/%s%s", furi_string_get_cstr(app->cwd), app->rename_buf, EXT);

    if(furi_string_equal(src, dst)) {
        show_msg(app, "Info", "Name unveraendert");
    } else if(storage_common_exists(app->storage, furi_string_get_cstr(dst))) {
        show_msg(app, "Fehler", "Name existiert schon");
    } else {
        FS_Error err =
            storage_common_rename(app->storage, furi_string_get_cstr(src), furi_string_get_cstr(dst));
        if(err == FSE_OK) {
            // Zwischenablage nachziehen, falls betroffen
            if(furi_string_equal(app->clip, src)) furi_string_set(app->clip, dst);
            show_msg(app, "OK", "Umbenannt");
        } else {
            show_msg(app, "Fehler", filesystem_api_error_get_desc(err));
        }
    }
    furi_string_free(src);
    furi_string_free(dst);
}

static bool custom_event_cb(void* ctx, uint32_t event) {
    App* app = ctx;
    if(event == EvtPopupDone) {
        reload_list(app);
        goto_view(app, ViewList);
        return true;
    }
    return false;
}

static bool navigation_cb(void* ctx) {
    App* app = ctx;
    switch(app->current) {
    case ViewList:
        if(!at_root(app)) {
            size_t pos = furi_string_search_rchar(app->cwd, '/');
            if(pos != FURI_STRING_FAILURE) furi_string_left(app->cwd, pos);
            reload_list(app);
            return true;
        }
        return false; // App beenden
    case ViewConfirm:
        goto_view(app, ViewActions);
        return true;
    case ViewActions:
    case ViewRename:
    case ViewPopup:
        reload_list(app);
        goto_view(app, ViewList);
        return true;
    }
    return false;
}

// Text-Input wird vor jedem Anzeigen neu initialisiert, damit der Puffer vorbelegt ist
static void setup_rename(App* app) {
    text_input_reset(app->rename);
    text_input_set_header_text(app->rename, "Neuer Name (ohne .sub)");
    text_input_set_result_callback(
        app->rename, rename_done_cb, app, app->rename_buf, sizeof(app->rename_buf), false);
}

static void actions_cb_wrapper(void* ctx, uint32_t index) {
    App* app = ctx;
    if(index == ActRename) {
        stem_of(furi_string_get_cstr(app->selected), app->rename_buf, sizeof(app->rename_buf));
        setup_rename(app);
        goto_view(app, ViewRename);
    } else {
        actions_cb(ctx, index);
    }
}

// ---------- Setup / Main ----------

int32_t sub_manager_app(void* p) {
    UNUSED(p);

    App* app = malloc(sizeof(App));
    memset(app, 0, sizeof(App));

    app->cwd = furi_string_alloc_set_str(ROOT_DIR);
    app->selected = furi_string_alloc();
    app->clip = furi_string_alloc();

    app->storage = furi_record_open(RECORD_STORAGE);
    storage_common_mkdir(app->storage, ROOT_DIR);
    app->gui = furi_record_open(RECORD_GUI);

    app->vd = view_dispatcher_alloc();
    view_dispatcher_set_event_callback_context(app->vd, app);
    view_dispatcher_set_custom_event_callback(app->vd, custom_event_cb);
    view_dispatcher_set_navigation_event_callback(app->vd, navigation_cb);

    app->list = submenu_alloc();
    app->actions = submenu_alloc();
    app->confirm = submenu_alloc();
    app->rename = text_input_alloc();
    app->popup = popup_alloc();

    submenu_set_header(app->actions, "Aktion");
    submenu_add_item(app->actions, "Kopieren", ActCopy, actions_cb_wrapper, app);
    submenu_add_item(app->actions, "Ausschneiden", ActCut, actions_cb_wrapper, app);
    submenu_add_item(app->actions, "Duplizieren", ActDuplicate, actions_cb_wrapper, app);
    submenu_add_item(app->actions, "Umbenennen", ActRename, actions_cb_wrapper, app);
    submenu_add_item(app->actions, "Loeschen", ActDelete, actions_cb_wrapper, app);

    submenu_set_header(app->confirm, "Wirklich loeschen?");
    submenu_add_item(app->confirm, "Abbrechen", 0, confirm_cb, app);
    submenu_add_item(app->confirm, "Ja, loeschen", 1, confirm_cb, app);

    view_dispatcher_add_view(app->vd, ViewList, submenu_get_view(app->list));
    view_dispatcher_add_view(app->vd, ViewActions, submenu_get_view(app->actions));
    view_dispatcher_add_view(app->vd, ViewConfirm, submenu_get_view(app->confirm));
    view_dispatcher_add_view(app->vd, ViewRename, text_input_get_view(app->rename));
    view_dispatcher_add_view(app->vd, ViewPopup, popup_get_view(app->popup));

    view_dispatcher_attach_to_gui(app->vd, app->gui, ViewDispatcherTypeFullscreen);

    reload_list(app);
    goto_view(app, ViewList);
    view_dispatcher_run(app->vd);

    view_dispatcher_remove_view(app->vd, ViewList);
    view_dispatcher_remove_view(app->vd, ViewActions);
    view_dispatcher_remove_view(app->vd, ViewConfirm);
    view_dispatcher_remove_view(app->vd, ViewRename);
    view_dispatcher_remove_view(app->vd, ViewPopup);
    submenu_free(app->list);
    submenu_free(app->actions);
    submenu_free(app->confirm);
    text_input_free(app->rename);
    popup_free(app->popup);
    view_dispatcher_free(app->vd);

    furi_record_close(RECORD_GUI);
    furi_record_close(RECORD_STORAGE);
    furi_string_free(app->cwd);
    furi_string_free(app->selected);
    furi_string_free(app->clip);
    free(app);
    return 0;
}
