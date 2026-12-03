# Le cœur et les composants d'interface (src/core.pri, src/ui.pri), compilés une seule fois pour tous les tests :
# chaque test s'y lie (cf. tests.pri) au lieu de recompiler toutes les sources. L'application n'en dépend pas.
TEMPLATE = lib
CONFIG += staticlib
CONFIG -= debug_and_release debug_and_release_target # un seul dossier de sortie, quelle que soit la plateforme
TARGET = p2plib
DESTDIR = $$OUT_PWD
include(../../src/core.pri)
include(../../src/ui.pri)
# Les ressources ne s'enregistrent pas toutes seules depuis une bibliothèque statique : chaque test les garde
RESOURCES =
# MSVC : plusieurs fichiers compilés à la fois (nmake n'en lance qu'un)
win32-msvc*: QMAKE_CXXFLAGS += /MP
