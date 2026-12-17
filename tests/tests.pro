# Tests unitaires : qmake ../tests/tests.pro && make && make check
TEMPLATE = subdirs
# p2plib : le cœur et l'interface, compilés une fois pour tous les tests (cf. tests.pri)
SUBDIRS += p2plib
TESTS = \
    tst_attachment \
    tst_avatar \
    tst_composer \
    tst_crypto \
    tst_edits \
    tst_invitation \
    tst_language \
    tst_links \
    tst_markup \
    tst_mentions \
    tst_mentioncompleter \
    tst_notifications \
    tst_person \
    tst_devicelink \
    tst_protocol \
    tst_reactions \
    tst_safetynumber \
    tst_vault \
    tst_apps \
    tst_passwords \
    tst_passworddialog \
    tst_browserbridge \
    tst_singleinstance \
    tst_torservice \
    tst_spellchecker \
    tst_filestore \
    tst_folderindex \
    tst_folderscanner \
    tst_foldersync \
    tst_folderdialog \
    tst_governance \
    tst_script \
    tst_groupnode \
    tst_hostilepeer \
    tst_hostileapp \
    tst_groupstore \
    tst_history \
    tst_connectionpolicy \
    tst_peerconnection \
    tst_chatmodel \
    tst_conversation \
    tst_mainwindow \
    tst_terminalsharing \
    tst_fuzz

# Console partagée de bout en bout (vrai shell, faux terminal) : Linux
linux: TESTS += tst_terminalsession
SUBDIRS += $$TESTS
for(test, TESTS): $${test}.depends = p2plib
