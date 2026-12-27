# Servidor Online de Salas UDP (`rbu_relay.py`) — Guía Oracle Cloud Always Free

Servidor ultraligero en Python 3 puro (cero dependencias externas, `< 15 MB` de RAM) para crear salas de 4 dígitos, listar salas abiertas y jugar **Rock Band Unplugged Multijugador** por Internet desde **PSP real** y **PPSSPP** sin VPN ni abrir puertos en tu casa.

> **Servidor Oficial de UnpluggedDeluxe:** viene preconfigurado por defecto en el plugin (`155.181.159.83:19733`, alojado en Oracle Cloud Santiago). Cualquier jugador puede cambiar a su propio servidor directamente desde el juego con **`□ SERVIDOR`** o editando `relay_ip` en `rbmulti.ini`.

## 1. Crear VM gratis en Oracle Cloud Always Free

1. Crea una cuenta en [Oracle Cloud Free Tier](https://www.oracle.com/cloud/free/) (elige región cercana, p. ej. **Santiago**, **São Paulo** o **Ashburn/Phoenix**).
2. Ve a **Compute → Instances → Create Instance**:
   - **Image:** `Ubuntu 22.04` o `Ubuntu 24.04` (Minimal o estándar).
   - **Shape:** `VM.Standard.E2.1.Micro` (AMD Always Free) o `VM.Standard.A1.Flex` (ARM Always Free, 1 OCPU / 6 GB RAM).
   - Descarga tu llave SSH (`.key`) y crea la instancia.
3. Abre los puertos UDP en el firewall de Oracle Cloud (**muy importante**):
   - Entra a tu instancia → clic en la **Subnet** → clic en **Default Security List** → **Add Ingress Rules**:
     - **Source CIDR:** `0.0.0.0/0`
     - **IP Protocol:** `UDP`
     - **Destination Port Range:** `19733-19734`
     - Guarda la regla.

## 2. Instalar el servidor (1 minuto)

Conéctate por SSH a tu VM de Oracle Cloud y ejecuta:

```bash
git clone https://github.com/aa44aaa44aaa/UnpluggedDeluxe.git
cd UnpluggedDeluxe/server
bash install_oracle.sh
```

Verás `Active: active (running)` y tu **IP pública fija** al final.

## 3. Configurar tu IP en el juego (opcional)

- En `rbmulti.ini` (dentro de `PSP/PLUGINS/rbmulti/` en PPSSPP o `SEPLUGINS/UnpluggedDeluxe/` en PSP real):
  ```ini
  relay_ip = TU_IP_DE_ORACLE
  relay_port = 19733
  ```
- O pon esa IP como `DEFAULT_RELAY_IP` en `rbmulti/src/net.c` y compila para que todos los usuarios se conecten automáticamente sin configurar nada.

## 4. Ver logs en vivo en la VM

```bash
sudo journalctl -u rbu-relay -f
```
