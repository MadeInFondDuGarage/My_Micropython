# Gestion de l'argument "clean"
if [ "${1:-}" = "clean" ]; then
    python3 -m esptool  erase_flash
    exit 0
fi

python3 -m esptool  write_flash 0 ./firmware/firmware.bin
