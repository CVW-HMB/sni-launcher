#include <gtk/gtk.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

static GtkWindow *window;
static GtkLabel *status;
static GtkButton *sni_button;
static GtkWidget *files_button;
static char *directory;
static gboolean restarting, busy;

// Match the executable, including SNI installations outside this bundle.
// A zombie no longer has a /proc/PID/exe link.
static pid_t find_process(const char *name, int stop_signal)
{
    g_autoptr(GDir) proc = g_dir_open("/proc", 0, NULL);
    pid_t found = 0;
    const char *entry;
    while (proc && (entry = g_dir_read_name(proc))) {
        if (!g_ascii_isdigit(*entry))
            continue;
        g_autofree char *path = g_build_filename("/proc", entry, "exe", NULL);
        struct stat info;
        if (lstat(path, &info) || info.st_uid != getuid())
            continue;
        g_autofree char *exe = g_file_read_link(path, NULL);
        if (!exe)
            continue;
        g_autofree char *base = g_path_get_basename(exe);
        if (!g_str_equal(base, name))
            continue;
        found = atoi(entry);
        if (!stop_signal)
            break;
        kill(found, stop_signal);
    }
    return found;
}

static gboolean listening(void)
{
    g_autoptr(GSocketClient) client = g_socket_client_new();
    g_socket_client_set_enable_proxy(client, FALSE);
    g_socket_client_set_timeout(client, 1);
    g_autoptr(GSocketConnection) conn =
        g_socket_client_connect_to_host(client, "127.0.0.1", 8191, NULL, NULL);
    return conn != NULL;
}

static gboolean refresh(gpointer data)
{
    if (!busy) {
        restarting = find_process("sni", 0) != 0;
        gtk_button_set_label(sni_button, restarting ? "Restart SNI" : "Start SNI");
        const char *message = "SNI is not running";
        if (restarting)
            message = listening() ? "SNI is running" : "SNI is starting…";
        gtk_label_set_text(status, message);
    }
    return G_SOURCE_CONTINUE;
}

static gboolean launch(const char *name, GError **error)
{
    g_autofree char *path = g_build_filename(directory, name, NULL);
    char *args[] = {path, NULL};
    return g_spawn_async(directory, args, NULL, G_SPAWN_DEFAULT, NULL, NULL, NULL, error);
}

static gboolean stop_sni(int stop_signal, int seconds)
{
    find_process("sni", stop_signal);
    gint64 deadline = g_get_monotonic_time() + seconds * G_TIME_SPAN_SECOND;
    while (find_process("sni", 0)) {
        if (g_get_monotonic_time() >= deadline)
            return FALSE;
        g_usleep(200000);
    }
    return TRUE;
}

static gboolean ensure_sni(gboolean restart, GError **error)
{
    if (restart) {
        g_autofree char *path = g_build_filename(directory, "sni", NULL);
        if (access(path, X_OK)) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "Cannot run bundled SNI");
            return FALSE;
        }
        if (!stop_sni(SIGTERM, 5) && !stop_sni(SIGKILL, 2)) {
            g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "Could not stop SNI");
            return FALSE;
        }
    }
    if (!find_process("sni", 0) && !launch("sni", error))
        return FALSE;

    gint64 deadline = g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND;
    do {
        if (listening() && find_process("sni", 0))
            return TRUE;
        g_usleep(200000);
    } while (g_get_monotonic_time() < deadline);
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_TIMED_OUT,
                        "SNI did not become ready on port 8191");
    return FALSE;
}

static gboolean open_files(GError **error)
{
    pid_t pid = find_process("manage_files", 0);
    if (!pid)
        return launch("manage_files", error);

    // X11 and XWayland expose window PIDs. Native Wayland needs SNFM cooperation.
    g_autofree char *id = g_strdup_printf("%d", pid);
    char *args[] = {"xdotool", "search", "--onlyvisible", "--all", "--pid", id, "--name", ".",
                    "windowactivate", "%1", NULL};
    int result;
    if (g_getenv("DISPLAY") &&
        g_spawn_sync(NULL, args, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL,
                     NULL, NULL, &result, NULL) && result == 0)
        return TRUE;
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "File Manager is already open");
    return FALSE;
}

enum Action { START, RESTART, FILES };

static void work(GTask *task, gpointer source, gpointer data, GCancellable *cancel)
{
    enum Action action = GPOINTER_TO_INT(data);
    GError *error = NULL;
    if (!ensure_sni(action == RESTART, &error) || (action == FILES && !open_files(&error)))
        g_task_return_error(task, error);
    else
        g_task_return_boolean(task, TRUE);
}

static void finished(GObject *source, GAsyncResult *result, gpointer data)
{
    g_autoptr(GError) error = NULL;
    busy = FALSE;
    gtk_window_set_deletable(window, TRUE);
    gtk_widget_set_sensitive(GTK_WIDGET(sni_button), TRUE);
    gtk_widget_set_sensitive(files_button, TRUE);
    refresh(NULL);
    if (!g_task_propagate_boolean(G_TASK(result), &error)) {
#if GTK_CHECK_VERSION(4, 10, 0)
        g_autoptr(GtkAlertDialog) dialog = gtk_alert_dialog_new("%s", error->message);
        gtk_alert_dialog_show(dialog, window);
#else
        GtkWidget *dialog = gtk_message_dialog_new(window, GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT,
            GTK_MESSAGE_INFO, GTK_BUTTONS_CLOSE, "%s", error->message);
        g_signal_connect(dialog, "response", G_CALLBACK(gtk_window_destroy), NULL);
        gtk_window_present(GTK_WINDOW(dialog));
#endif
    }
}

static void clicked(GtkWidget *button, gpointer data)
{
    enum Action action = restarting ? RESTART : START;
    if (button == files_button)
        action = FILES;
    busy = TRUE;
    gtk_window_set_deletable(window, FALSE);
    gtk_widget_set_sensitive(GTK_WIDGET(sni_button), FALSE);
    gtk_widget_set_sensitive(files_button, FALSE);
    const char *messages[] = {"Starting SNI…", "Restarting SNI…", "Opening File Manager…"};
    gtk_label_set_text(status, messages[action]);
    g_autoptr(GTask) task = g_task_new(NULL, NULL, finished, NULL);
    g_task_set_task_data(task, GINT_TO_POINTER(action), NULL);
    g_task_run_in_thread(task, work);
}

static void activate(GtkApplication *app, gpointer data)
{
    if (window) {
        gtk_window_present(window);
        return;
    }
    window = GTK_WINDOW(gtk_application_window_new(app));
    gtk_window_set_title(window, "SNI Launcher");
    gtk_window_set_resizable(window, FALSE);
    gtk_window_set_default_size(window, 300, 140);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_margin_top(box, 20);
    gtk_widget_set_margin_bottom(box, 20);
    gtk_widget_set_margin_start(box, 20);
    gtk_widget_set_margin_end(box, 20);
    gtk_window_set_child(window, box);
    status = GTK_LABEL(gtk_label_new(NULL));
    sni_button = GTK_BUTTON(gtk_button_new());
    files_button = gtk_button_new_with_label("Open File Manager");
    gtk_box_append(GTK_BOX(box), GTK_WIDGET(status));
    gtk_box_append(GTK_BOX(box), GTK_WIDGET(sni_button));
    gtk_box_append(GTK_BOX(box), files_button);
    g_signal_connect(sni_button, "clicked", G_CALLBACK(clicked), NULL);
    g_signal_connect(files_button, "clicked", G_CALLBACK(clicked), NULL);
    refresh(NULL);
    g_timeout_add(1500, refresh, NULL);
    gtk_window_present(window);
}

int main(int argc, char **argv)
{
    g_autofree char *exe = g_file_read_link("/proc/self/exe", NULL);
    if (!exe)
        return 1;
    directory = g_path_get_dirname(exe);
    g_autoptr(GtkApplication) app = gtk_application_new("com.cvw_hmb.SniLauncher", 0);
    g_signal_connect(app, "activate", G_CALLBACK(activate), NULL);
    int result = g_application_run(G_APPLICATION(app), argc, argv);
    g_free(directory);
    return result;
}
