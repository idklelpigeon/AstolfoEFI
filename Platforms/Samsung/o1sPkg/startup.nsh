@echo -off
echo === BOOT ENTRIES ===
bcfg boot dump
echo === HII / FORM BROWSER ===
dh -p FormBrowser2
dh -p HiiDatabase
echo === MANUAL UIAPP TEST ===
fs0:
UiApp.efi
echo UiApp status: %lasterror%
