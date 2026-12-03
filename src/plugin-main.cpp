/*
VX.Stream pour OBS
Copyright (C) 2026 Valerix (Jaime Pires) <support@valerix.stream>

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program. If not, see <https://www.gnu.org/licenses/>
*/

// Étape 1 (palier B) : le plugin devient autonome —
//   • docks navigateur créés NATIVEMENT (via le CEF d'obs-browser), plus
//     besoin de l'installeur qui écrivait ExtraBrowserDocks dans user.ini ;
//   • thème « Valerix » copié dans les thèmes utilisateur ;
//   • menu VX.Stream : cases afficher/masquer par dock + raccourcis web.

#include <obs-module.h>
#include <obs-frontend-api.h>
#include <plugin-support.h>

#include <QMainWindow>
#include <QMenuBar>
#include <QMenu>
#include <QAction>
#include <QMessageBox>
#include <QDesktopServices>
#include <QUrl>

#include "vx-account.hpp"
#include "vx-backtrack.hpp"
#include "vx-backup.hpp"
#include "vx-docks.hpp"
#include "vx-events.hpp"
#include "vx-nowplaying.hpp"
#include "vx-ms-dock.hpp"
#include "vx-multistream.hpp"
#include "vx-report.hpp"
#include "vx-scenes.hpp"
#include "vx-theme.hpp"
#include "vx-updater.hpp"
#include "vx-vertical.hpp"
#include "vx-vertical-dock.hpp"
#include "vx-webdialog.hpp"

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE(PLUGIN_NAME, "en-US")

static bool themeInstalled = false;

static void open_url(const char *url)
{
	QDesktopServices::openUrl(QUrl(QString::fromUtf8(url)));
}

static void add_vx_menu(void)
{
	auto *window = static_cast<QMainWindow *>(obs_frontend_get_main_window());
	if (!window) {
		obs_log(LOG_WARNING, "fenêtre principale introuvable, menu non ajouté");
		return;
	}

	QMenu *menu = window->menuBar()->addMenu(QStringLiteral("VX.Stream"));

	// ── VX.Stream Docks : TOUS les docks Valerix regroupés ICI, pour ne pas
	// avoir à les chercher dans le menu « Docks » d'OBS. Ce sont des cases à
	// cocher natives (toggleViewAction) : afficher/masquer toujours synchronisé.
	QMenu *panels = menu->addMenu(QStringLiteral("VX.Stream Docks"));

	if (vx_docks_available()) {
		size_t n = 0;
		const char *const *ids = vx_dock_ids(&n);
		for (size_t i = 0; i < n; i++) {
			QAction *a = vx_dock_toggle_action(ids[i]);
			if (a)
				panels->addAction(a);
		}
	} else {
		QAction *warn = panels->addAction(QStringLiteral("⚠ Docks web indisponibles (obs-browser manquant)"));
		warn->setEnabled(false);
	}

	// Docks Qt natifs (vx_dock_toggle_action retrouve n'importe quel QDockWidget
	// par son id) : Multistream + les trois docks verticaux.
	panels->addSeparator();
	for (const char *id : {"vx_multistream", "vx_vertical", "vx_vertical_scenes", "vx_vertical_sources"}) {
		QAction *a = vx_dock_toggle_action(id);
		if (a)
			panels->addAction(a);
	}

	menu->addSeparator();

	// Case à cocher « scènes liées » : juste sous les docks, là où on règle le
	// comportement du 9:16.
	QAction *lien = menu->addAction(QStringLiteral("Scènes verticales liées"));
	lien->setCheckable(true);
	lien->setChecked(vx_vert_linked());
	lien->setToolTip(QStringLiteral("La scène verticale suit la scène OBS quand les deux portent le même nom."));
	QObject::connect(lien, &QAction::toggled, [](bool on) { vx_vert_set_linked(on); });

	// Backtrack : case d'activation + enregistrement manuel. Le raccourci
	// clavier se règle dans Paramètres → Raccourcis (« VX Backtrack »).
	QMenu *bt = menu->addMenu(QStringLiteral("Backtrack vertical"));
	QAction *btOn = bt->addAction(QStringLiteral("Activer pendant le direct"));
	btOn->setCheckable(true);
	btOn->setChecked(vx_backtrack_enabled());
	btOn->setToolTip(QStringLiteral("Garde les dernières secondes du canvas 9:16 en mémoire. "
					"Encode en continu : à n'allumer que si vous vous en servez."));
	QObject::connect(btOn, &QAction::toggled, [](bool on) { vx_backtrack_set_enabled(on); });
	QAction *btSave = bt->addAction(QStringLiteral("💾 Enregistrer l'extrait maintenant"));
	QObject::connect(btSave, &QAction::triggered, [] { vx_backtrack_save(); });
	bt->addSeparator();
	for (int s : {60, 120, 180, 300}) {
		QAction *a = bt->addAction(QStringLiteral("Durée : %1 s").arg(s));
		a->setCheckable(true);
		a->setChecked(vx_backtrack_seconds() == s);
		QObject::connect(a, &QAction::triggered, [s, bt] {
			vx_backtrack_set_seconds(s);
			// Les durées sont exclusives : on décoche les autres à la main,
			// un QActionGroup serait plus lourd pour quatre entrées.
			for (QAction *x : bt->actions())
				if (x->isCheckable() && x->text().startsWith(QStringLiteral("Durée")))
					x->setChecked(x->text() == QStringLiteral("Durée : %1 s").arg(s));
		});
	}

	QAction *theme = menu->addAction(QStringLiteral("Activer le thème Valerix…"));
	QObject::connect(theme, &QAction::triggered, [window] {
		QMessageBox::information(
			window, QStringLiteral("Thème Valerix"),
			themeInstalled
				? QStringLiteral(
					  "Le thème est installé.\n\nParamètres → Apparence → Thème : « Valerix »,\npuis appliquez.")
				: QStringLiteral(
					  "Le thème n'a pas pu être installé.\nConsultez le journal OBS (vx-stream)."));
	});

	menu->addSeparator();

	// ── Stream Setup : tout ce qui prépare le stream (overlays, scènes, docks,
	// migration depuis un autre bot). NB : la gestion du Multistream vit dans le
	// dock « VX Multistream » (bouton « Gérer les destinations ») — plus d'entrée
	// de menu en doublon.
	QMenu *setup = menu->addMenu(QStringLiteral("Stream Setup"));

	QAction *scenes = setup->addAction(QStringLiteral("➕ Ajouter mes overlays à la scène…"));
	QObject::connect(scenes, &QAction::triggered, [] { vx_scenes_show_dialog(); });

	QAction *ovPage = setup->addAction(QStringLiteral("🖼 Gérer mes overlays (site)…"));
	QObject::connect(ovPage, &QAction::triggered, [] { open_url("https://valerix.stream/dashboard/overlays"); });

	QAction *docksCfg = setup->addAction(QStringLiteral("⚙ Configurer mes docks…"));
	QObject::connect(docksCfg, &QAction::triggered, [] { open_url("https://valerix.stream/obs"); });

	QAction *importBots = setup->addAction(QStringLiteral("⇩ Importer depuis un autre bot…"));
	QObject::connect(importBots, &QAction::triggered, [] { open_url("https://valerix.stream/dashboard/import"); });

	// ── Émulateur d'événements : faux follow/sub/raid… pour tester les overlays
	// sans attendre un vrai événement (parité SE.Live).
	QAction *emu = menu->addAction(QStringLiteral("🧪 Émulateur d'événements…"));
	QObject::connect(emu, &QAction::triggered, [] {
		vx_webdialog_open("VX.Stream — Émulateur d'événements", "https://valerix.stream/obs/emulator", 560,
				  620);
	});

	vx_backup_add_menu(menu);

	menu->addSeparator();

	QAction *dash = menu->addAction(QStringLiteral("Ouvrir mon dashboard Valerix…"));
	QObject::connect(dash, &QAction::triggered, [] { open_url("https://valerix.stream/dashboard"); });

	// Connexion / déconnexion au compte Valerix (session partagée des docks).
	vx_account_add_menu(menu);

	menu->addSeparator();

	// ── Aide : signalement (ticket support Valerix, diagnostic joint) + Discord.
	QMenu *help = menu->addMenu(QStringLiteral("Aide"));

	QAction *report = help->addAction(QStringLiteral("🐞 Signaler un problème…"));
	QObject::connect(report, &QAction::triggered, [] { vx_report_show(); });

	QAction *discord = help->addAction(QStringLiteral("💬 Support en direct (Discord)…"));
	QObject::connect(discord, &QAction::triggered, [] { open_url("https://discord.com/invite/s3rjtcVtse"); });

	QAction *checkUpd = menu->addAction(QStringLiteral("Vérifier les mises à jour…"));
	QObject::connect(checkUpd, &QAction::triggered, [menu] { vx_updater_check_manual(menu); });

	QAction *about = menu->addAction(QStringLiteral("VX.Stream v%1").arg(PLUGIN_VERSION));
	about->setEnabled(false);

	obs_log(LOG_INFO, "menu VX.Stream ajouté à la barre de menus");

	// Vérification de mise à jour en arrière-plan (jamais bloquant).
	vx_updater_check(menu);

	// Sans compte Valerix, les docks n'affichent qu'un écran de connexion :
	// autant proposer la connexion tout de suite plutôt que de laisser
	// découvrir des panneaux vides.
	vx_account_require_login();
}

static void on_frontend_event(enum obs_frontend_event event, void *)
{
	switch (event) {
	// FINISHED_LOADING : l'UI est construite. Ordre importe — les docks
	// d'abord (le menu récupère leurs toggleViewAction).
	case OBS_FRONTEND_EVENT_FINISHED_LOADING:
		vx_create_docks();
		vx_ms_dock_create(); // avant le menu : il récupère son toggleViewAction
		vx_vert_init();      // le canvas AVANT son dock (l'aperçu le référence)
		vx_vert_dock_create();
		vx_backtrack_init(); // raccourci clavier + réglages, avant le menu
		themeInstalled = vx_install_theme();
		add_vx_menu();
		break;
	// Scènes liées : la verticale suit la scène principale quand les deux
	// portent le même nom (parité SE.Live). Sans ça, il faut basculer DEUX
	// fois à chaque changement de scène, en direct.
	case OBS_FRONTEND_EVENT_SCENE_CHANGED:
		vx_vert_follow_main_scene();
		break;
	case OBS_FRONTEND_EVENT_STREAMING_STARTED:
		// Démarre TOUTES les destinations activées (horizontales ET verticales :
		// le canvas 9:16 est diffusé par les cibles Multistream marquées vertical).
		vx_ms_on_streaming_started();
		// Le tampon de relecture vertical ne tourne QUE pendant le direct :
		// il encode en continu, l'allumer hors live brûlerait du CPU à vide.
		vx_backtrack_start();
		break;
	// STOPPING (pas STOPPED) : nos sorties partagent les encodeurs du
	// stream principal, elles doivent lâcher prise avant qu'il ne finisse.
	case OBS_FRONTEND_EVENT_STREAMING_STOPPING:
		vx_ms_on_streaming_stopping();
		vx_backtrack_stop();
		break;
	// EXIT : détruire les docks CEF MAINTENANT, avant le déchargement des
	// modules — sinon crash garanti à chaque fermeture (cf. vx_destroy_docks).
	case OBS_FRONTEND_EVENT_EXIT:
		vx_ms_on_streaming_stopping();
		vx_backtrack_stop();     // libère la sortie AVANT le canvas qu'elle référence
		vx_scenes_shutdown();    // contient un widget CEF — même règle que les docks
		vx_webdialog_shutdown(); // idem (émulateur / signalement)
		vx_ms_dock_destroy();
		vx_vert_dock_destroy(); // détruit l'obs_display AVANT de libérer le canvas
		vx_vert_shutdown();
		vx_destroy_docks();
		break;
	default:
		break;
	}
}

bool obs_module_load(void)
{
	vx_ms_load();
	// Flux d'évènements Valerix : actions à exécuter sur ce PC (Voicemod…).
	// Démarre systématiquement ; sans jeton connu il attend sagement.
	vx_events_start();
	vx_nowplaying_start();
	obs_frontend_add_event_callback(on_frontend_event, nullptr);
	obs_log(LOG_INFO, "VX.Stream chargé (version %s)", PLUGIN_VERSION);
	return true;
}

void obs_module_unload(void)
{
	// Sans ce remove, le frontend garde un pointeur vers notre code après le
	// déchargement de la DLL → crash à la fermeture d'OBS dès qu'un événement
	// tardif arrive (c'est le bug « OBS a planté » systématique à l'exit).
	obs_frontend_remove_event_callback(on_frontend_event, nullptr);
	// AVANT les autres arrêts : le fil du flux peut être en train d'écrire dans
	// le journal, et il doit être joint avant que la DLL ne se décharge.
	vx_events_stop();
	vx_nowplaying_stop();
	vx_updater_shutdown();
	vx_report_shutdown();
	vx_ms_shutdown();
	obs_log(LOG_INFO, "VX.Stream déchargé");
}
