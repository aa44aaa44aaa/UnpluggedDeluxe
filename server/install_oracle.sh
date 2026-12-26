#!/usr/bin/env bash
# Instalador automático del servidor de salas UDP UnpluggedDeluxe en Oracle Cloud Always Free (Ubuntu / Oracle Linux)
set -euo pipefail

echo "=== Instalando UnpluggedDeluxe Online Relay Server ==="
sudo mkdir -p /opt/rbu-relay
sudo cp "$(dirname "$0")/rbu_relay.py" /opt/rbu-relay/rbu_relay.py
sudo chmod +x /opt/rbu-relay/rbu_relay.py

# Abrir puertos UDP 19733-19734 en el firewall interno de la VM (Oracle Cloud trae reglas iptables por defecto)
if command -v ufw >/dev/null 2>&1 && sudo ufw status | grep -q "Status: active"; then
    sudo ufw allow 19733:19734/udp
elif command -v firewall-cmd >/dev/null 2>&1 && sudo systemctl is-active --quiet firewalld; then
    sudo firewall-cmd --permanent --add-port=19733-19734/udp
    sudo firewall-cmd --reload
else
    sudo iptables -I INPUT 1 -p udp --dport 19733:19734 -j ACCEPT
    if command -v netfilter-persistent >/dev/null 2>&1; then
        sudo netfilter-persistent save
    elif [ -d /etc/iptables ]; then
        sudo sh -c 'iptables-save > /etc/iptables/rules.v4'
    fi
fi

# Crear servicio systemd persistente (arranca solo si se reinicia la VM)
sudo tee /etc/systemd/system/rbu-relay.service >/dev/null <<'EOF'
[Unit]
Description=UnpluggedDeluxe Online UDP Room & Relay Server
After=network-online.target
Wants=network-online.target

[Service]
Type=simple
ExecStart=/usr/bin/python3 /opt/rbu-relay/rbu_relay.py --host 0.0.0.0 --port 19733 --xport 19734
Restart=always
RestartSec=2
User=nobody

[Install]
WantedBy=multi-user.target
EOF

sudo systemctl daemon-reload
sudo systemctl enable --now rbu-relay
sudo systemctl status rbu-relay --no-pager

echo ""
echo "LISTO! Recuerda también abrir UDP 19733-19734 en la consola web de Oracle Cloud:"
echo "  Networking -> Virtual Cloud Networks -> tu VCN -> Security Lists -> Default Security List"
echo "  -> Add Ingress Rules -> Source CIDR: 0.0.0.0/0 | IP Protocol: UDP | Destination Port Range: 19733-19734"
echo ""
echo "Tu IP pública es:"
curl -4 -s https://ifconfig.me || true
echo ""
