# Script PlatformIO (extra_scripts de l'environnement esp32s3_eth) : après la compilation, réunit le chargeur
# de démarrage, la table des partitions, boot_app0 et le firmware en une seule image, factory.bin, à écrire
# à l'adresse 0 par l'USB pour le premier chargement :  esptool --chip esp32s3 write-flash 0x0 factory.bin
# Les mises à jour par la page web utilisent firmware.bin, pas cette image.
Import("env")  # noqa: F821 (fourni par PlatformIO)


def merge(source, target, env):
    board = env.BoardConfig()
    out = env.subst("$BUILD_DIR/factory.bin")
    args = ["--chip", board.get("build.mcu"), "merge-bin", "-o", out,
            "--flash-mode", env.subst("${__get_board_flash_mode(__env__)}"),
            "--flash-freq", env.subst("${__get_board_f_image(__env__)}"),
            "--flash-size", board.get("upload.flash_size", "16MB")]
    for offset, image in env["FLASH_EXTRA_IMAGES"]:
        args += [offset, env.subst(image)]
    args += [env.subst("$ESP32_APP_OFFSET"), str(target[0])]
    cmd = " ".join(['"%s"' % env.subst("$OBJCOPY")] + ['"%s"' % a for a in args])
    if env.Execute(env.VerboseAction(cmd, "Image d'usine : " + out)):
        env.Exit(1)


env.AddPostAction("$BUILD_DIR/${PROGNAME}.bin", merge)  # noqa: F821
