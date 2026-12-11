#
# Makefile maestro de libGPP-Engine
#

# Plataformas soportadas
PLATFORMS := gc ps2 psp 

# Mensaje por defecto
help:
	@echo "Uso:"
	@echo "  make <plataforma>"
	@echo ""
	@echo "Plataformas disponibles:"
	@echo "  gc         Compila para GameCube"
	@echo "  ps2        Compila para PlayStation 2"
	@echo "  psp        Compila para PSP"
	@echo ""
	@echo "Ejemplo:"
	@echo "  make gc"


# GameCube
gc:
	@echo "=== Compilando libGPP-Engine para GameCube ==="
	$(MAKE) -C platform/gamecube

# PlayStation 2
ps2:
	@echo "=== Compilando libGPP-Engine para PS2 ==="
	$(MAKE) -C platform/ps2

ps2-run:
	@echo "=== Ejecutando PS2 ==="
	$(MAKE) -C platform/ps2 run

ps2-reset:
	@echo "=== Reset PS2 ==="
	$(MAKE) -C platform/ps2 reset

# PSP
psp:
	@echo "=== Compilando libGPP-Engine para PSP ==="
	$(MAKE) -C platform/psp


# Compilar todo
all:
	@echo "=== Compilando TODAS las plataformas ==="
	@for p in $(PLATFORMS); do \
		$(MAKE) $$p; \
	done

# Limpiar todos los builds
clean:
	@echo "=== Limpiando todos los builds ==="
	rm -rf build/*
	rm -rf bin/*
	$(MAKE) -C platform/gamecube clean
	$(MAKE) -C platform/ps2 clean
	$(MAKE) -C platform/psp clean

.PHONY: help gc ps2 ps2-run ps2-reset psp all clean