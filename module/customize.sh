#!/system/bin/sh
# Magisk / KernelSU / APatch module installer script.
SKIPMOUNT=false
PROPFILE=false
POSTFSDATA=false
LATESTARTSERVICE=false

ui_print "********************************************"
ui_print " ReShade Android (GLES 3.x injector)"
ui_print " Version: $(grep '^version=' "$MODPATH/module.prop" 2>/dev/null | cut -d= -f2)"
ui_print " Select target games in ReShade Manager."
ui_print "********************************************"

set_perm_recursive "$MODPATH" 0 0 0755 0644
set_perm "$MODPATH/zygisk/arm64-v8a.so" 0 0 0755
set_perm "$MODPATH/customize.sh" 0 0 0755
