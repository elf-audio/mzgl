/**
 * linuxGtkDialogs.cpp - see linuxGtkDialogs.h
 *
 * Originally compiled with
 * g++ main.cpp `pkg-config --libs --cflags gtk+-2.0`
 */

#include "linuxGtkDialogs.h"

#include <gtk/gtk.h>

namespace linuxGtkDialogs {
	namespace {
		// handle whatever GTK still has queued, so a destroyed dialog really goes away
		void flushEvents() {
			while (g_main_context_iteration(nullptr, false))
				;
		}

		Result runFileChooser(GtkWidget *dialog) {
			const auto res = gtk_dialog_run(GTK_DIALOG(dialog));
			flushEvents();

			Result result;
			if (res == GTK_RESPONSE_ACCEPT) {
				if (char *filename = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(dialog))) {
					result.code = 1;
					result.text = filename;
					g_free(filename);
				}
			}
			gtk_widget_destroy(dialog);
			flushEvents();
			return result;
		}

		GtkWidget *newFileChooser(const std::string &msg, GtkFileChooserAction action, const char *acceptLabel) {
			return gtk_file_chooser_dialog_new(msg.c_str(),
											   nullptr,
											   action,
											   "Cancel",
											   GTK_RESPONSE_CANCEL,
											   acceptLabel,
											   GTK_RESPONSE_ACCEPT,
											   nullptr);
		}

		int runAndDestroy(GtkWidget *dialog) {
			const auto res = gtk_dialog_run(GTK_DIALOG(dialog));
			gtk_widget_destroy(dialog);
			flushEvents();
			return res;
		}
	} // namespace

	bool init() {
		return gtk_init_check(nullptr, nullptr) == TRUE;
	}

	Result saveFile(const std::string &msg, const std::string &defaultFileName) {
		GtkWidget *dialog = newFileChooser(msg, GTK_FILE_CHOOSER_ACTION_SAVE, "Save");
		gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(dialog), true);
		gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(dialog), defaultFileName.c_str());
		return runFileChooser(dialog);
	}

	Result openFile(const std::string &msg, const std::vector<std::string> &allowedExtensions) {
		GtkWidget *dialog = newFileChooser(msg, GTK_FILE_CHOOSER_ACTION_OPEN, "Open");
		if (!allowedExtensions.empty()) {
			auto *filter = gtk_file_filter_new();
			gtk_file_filter_set_name(filter, "allowed files");
			for (const auto &ext: allowedExtensions) {
				const std::string glob = "*." + ext;
				gtk_file_filter_add_pattern(filter, glob.c_str());
			}
			gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(dialog), filter);
		}
		return runFileChooser(dialog);
	}

	Result chooseFolder(const std::string &msg) {
		return runFileChooser(newFileChooser(msg, GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER, "Open"));
	}

	Result textbox(const std::string &title, const std::string &msg, const std::string &text) {
		GtkWidget *dialog =
			gtk_dialog_new_with_buttons(title.c_str(), nullptr, (GtkDialogFlags) 0, "OK", 1, "Cancel", 2, nullptr);

		GtkWidget *label = gtk_label_new(msg.c_str());
		gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), label);

		GtkWidget *entry = gtk_entry_new();
		gtk_entry_set_max_length(GTK_ENTRY(entry), 0);
		gtk_entry_set_text(GTK_ENTRY(entry), text.c_str());
		gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), entry);

		gtk_widget_show_all(dialog);

		const auto res = gtk_dialog_run(GTK_DIALOG(dialog));
		flushEvents();

		Result result;
		if (res == 1) {
			result.code = 1;
			result.text = gtk_entry_get_text(GTK_ENTRY(entry));
		}
		gtk_widget_destroy(dialog);
		flushEvents();
		return result;
	}

	Result alert(const std::string &title, const std::string &msg) {
		GtkWidget *dialog =
			gtk_message_dialog_new(nullptr, GTK_DIALOG_MODAL, GTK_MESSAGE_INFO, GTK_BUTTONS_OK, "%s", msg.c_str());
		gtk_window_set_title(GTK_WINDOW(dialog), title.c_str());
		runAndDestroy(dialog);
		return {1, {}};
	}

	Result confirm(const std::string &title, const std::string &msg) {
		GtkWidget *dialog = gtk_message_dialog_new(
			nullptr, GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION, GTK_BUTTONS_OK_CANCEL, "%s", msg.c_str());
		gtk_window_set_title(GTK_WINDOW(dialog), title.c_str());
		return {runAndDestroy(dialog) == GTK_RESPONSE_OK ? 1 : 0, {}};
	}

	Result buttons(const std::string &title,
				   const std::string &msg,
				   const std::vector<std::string> &labels,
				   bool withCancel) {
		GtkWidget *dialog =
			gtk_dialog_new_with_buttons(title.c_str(), nullptr, (GtkDialogFlags) 0, nullptr, nullptr);
		const int numButtons = static_cast<int>(labels.size());
		for (int i = 0; i < numButtons; i++) {
			gtk_dialog_add_button(GTK_DIALOG(dialog), labels[i].c_str(), i + 1);
		}
		if (withCancel) {
			gtk_dialog_add_button(GTK_DIALOG(dialog), "Cancel", numButtons + 1);
		}

		GtkWidget *label = gtk_label_new(msg.c_str());
		gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), label);
		gtk_widget_show_all(dialog);

		const int res = runAndDestroy(dialog);
		return {res >= 1 && res <= numButtons ? res : 0, {}};
	}
} // namespace linuxGtkDialogs
