import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.patches import FancyBboxPatch, FancyArrowPatch


def draw_box(
    ax, x, y, w, h, title, lines,
    edge="#1e3a5f", face="#ffffff", header_face="#1e3a5f",
    title_color="#ffffff", text_color="#1f2937",
    title_size=9.3, body_size=7.7, header_h=0.40, lw=1.5, ls="-"
):
    box = FancyBboxPatch(
        (x, y), w, h,
        boxstyle="round,pad=0.03,rounding_size=0.11",
        linewidth=lw, linestyle=ls, edgecolor=edge, facecolor=face, zorder=2
    )
    ax.add_patch(box)
    hdr = FancyBboxPatch(
        (x, y + h - header_h), w, header_h,
        boxstyle="round,pad=0.03,rounding_size=0.09",
        linewidth=0, facecolor=header_face, zorder=3
    )
    ax.add_patch(hdr)
    ax.text(
        x + w / 2, y + h - header_h / 2, title,
        ha="center", va="center", fontsize=title_size, fontweight="bold",
        color=title_color, zorder=4
    )
    body_top = y + h - header_h - 0.12
    body_h = h - header_h - 0.18
    n = len(lines)
    if n > 0:
        step = body_h / n
        for idx, line in enumerate(lines):
            ly = body_top - (idx + 0.5) * step
            ax.text(
                x + 0.12, ly, line,
                ha="left", va="center", fontsize=body_size,
                color=text_color, zorder=4
            )


def draw_subbox(
    ax, x, y, w, h, title, lines,
    edge="#0f766e", face="#f0fdfa", title_color="#115e59",
    text_color="#1f2937", title_size=8.2, body_size=7.3
):
    box = FancyBboxPatch(
        (x, y), w, h,
        boxstyle="round,pad=0.025,rounding_size=0.08",
        linewidth=1.1, edgecolor=edge, facecolor=face, zorder=3
    )
    ax.add_patch(box)
    ax.text(
        x + 0.11, y + h - 0.17, title,
        ha="left", va="center", fontsize=title_size, fontweight="bold",
        color=title_color, zorder=4
    )
    body_top = y + h - 0.34
    body_h = h - 0.39
    n = len(lines)
    if n > 0:
        step = body_h / n
        for idx, line in enumerate(lines):
            ly = body_top - (idx + 0.5) * step
            ax.text(
                x + 0.13, ly, line,
                ha="left", va="center", fontsize=body_size,
                color=text_color, zorder=4
            )


def draw_arrow(
    ax, x1, y1, x2, y2, label="", color="#334155", rad=0.0,
    style="<|-|>", label_offset=(0, 0.34), lw=1.6, ls="-", label_bg="#ffffff"
):
    arrow = FancyArrowPatch(
        (x1, y1), (x2, y2),
        connectionstyle=f"arc3,rad={rad}",
        arrowstyle=f"{style},head_length=6,head_width=3.5",
        linewidth=lw, linestyle=ls, color=color, zorder=5
    )
    ax.add_patch(arrow)
    if label:
        mx = (x1 + x2) / 2 + label_offset[0]
        my = (y1 + y2) / 2 + label_offset[1]
        ax.text(
            mx, my, label,
            ha="center", va="center", fontsize=7.0, fontweight="bold",
            color=color, zorder=6,
            bbox=dict(
                boxstyle="round,pad=0.16", facecolor=label_bg,
                edgecolor=color, linewidth=0.75, alpha=0.96
            )
        )


def main():
    fig, ax = plt.subplots(figsize=(15.0, 7.8), dpi=300)
    ax.set_xlim(0, 15.0)
    ax.set_ylim(0, 7.8)
    ax.axis("off")
    fig.patch.set_facecolor("#ffffff")

    # Title banner
    ax.text(
        7.5, 7.48,
        "Airtomic System Architecture & Data Flow",
        ha="center", va="center", fontsize=15.0, fontweight="bold", color="#0f172a"
    )
    ax.text(
        7.5, 7.15,
        "Privacy-First (No Camera)  |  Non-Invasive (5V DC Servos)  |  Embedded Depth: E1 RTOS · E2 ISR · E4 Reliable · E5 TLS/RBAC · E7 On-Device AI",
        ha="center", va="center", fontsize=8.6, color="#475569"
    )

    # Column zone headers
    zones = [
        (0.25, 6.72, 3.25, "1. EDGE SENSOR NODES", "#ecfdf5", "#047857"),
        (4.65, 6.72, 5.30, "2. ESP32 GATEWAY (GW01) — REAL-TIME & AI", "#eff6ff", "#1d4ed8"),
        (11.10, 6.72, 3.65, "3. CLOUD, DASHBOARD & ALERTS", "#f5f3ff", "#6d28d9"),
    ]
    for zx, zy, zw, zt, zbg, zfg in zones:
        ax.add_patch(FancyBboxPatch(
            (zx, zy - 0.16), zw, 0.32,
            boxstyle="round,pad=0.02,rounding_size=0.08",
            facecolor=zbg, edgecolor=zfg, linewidth=0.9, zorder=1
        ))
        ax.text(zx + zw / 2, zy, zt, ha="center", va="center",
                fontsize=8.3, fontweight="bold", color=zfg, zorder=2)

    # ---------------- COLUMN 1: SENSOR NODES ----------------
    draw_box(
        ax, 0.25, 3.45, 3.25, 2.90,
        title="Physical Node: SN01 (ESP32)",
        lines=[
            "Mounted at AC Vent (5V DC)",
            "• DHT11 (GPIO 4): Temp & Humidity",
            "• SW-420 (GPIO 27 ISR): AC Fallback",
            "• Status LED (GPIO 2): ACK / Fail",
            "• Period: 5 s (NODE_PERIOD_MS)",
            "• Retry 3x (200 ms) + Ch Sweep 1-13",
        ],
        edge="#047857", face="#f0fdf4", header_face="#047857"
    )

    draw_box(
        ax, 0.25, 0.85, 3.25, 2.00,
        title="Simulated Nodes: SN02, SN03",
        lines=[
            "Scalability Demo (2/3 Tier)",
            "• sim_nodes.ino / firebase_sim_nodes.py",
            "• Identical NodeMsg (26 B) contract",
            "• Independent AI slots (max 8 nodes)",
            "• Isolated from SN01 physical servos",
        ],
        edge="#0f766e", face="#f8fafc", header_face="#0f766e", ls="--"
    )

    # ---------------- COLUMN 2: GATEWAY GW01 ----------------
    ax.add_patch(FancyBboxPatch(
        (4.65, 0.45), 5.30, 5.95,
        boxstyle="round,pad=0.04,rounding_size=0.14",
        linewidth=1.8, edgecolor="#1d4ed8", facecolor="#f8fafc", zorder=1
    ))

    draw_subbox(
        ax, 4.82, 4.92, 4.96, 1.34,
        title="Gateway Local Sensors (3 Wired Sensors -> Total 5 Sensors: M1)",
        lines=[
            "• LDR Module (GPIO 34 ADC): 16-sample trimmed filter (100 Hz ripple-free)",
            "• HC-SR501 PIR (GPIO 32): Deferred ISR -> pirEventTask (E2, 60s warm-up)",
            "• HC-SR04 Ultrasonic (GPIO 27/33, 3.3V div.): Doorway Median-of-3",
        ],
        edge="#2563eb", face="#eff6ff", title_color="#1e40af"
    )

    draw_subbox(
        ax, 4.82, 3.42, 4.96, 1.34,
        title="FreeRTOS Multitasking (E1: 5 Tasks, 5 Queues) & Reliability (E4)",
        lines=[
            "• P4 servoTask | P3 aiControlTask, pirEventTask | P2 uploadTask | P1 discord/loop",
            "• Dedup Window (seq) + Store-and-Forward cloudQueue (64 slots > 5 min)",
            "• Auto Wi-Fi Reconnect Watchdog + NTP Thai Time Sync (UTC+7)",
        ],
        edge="#0284c7", face="#f0f9ff", title_color="#075985"
    )

    draw_subbox(
        ax, 4.82, 1.90, 4.96, 1.36,
        title="On-Device Dual ML Engine (E7 — 496 B Flash, 0 B Heap, Works Offline)",
        lines=[
            "• Model 1 (420 B): Tiny MLP (7->8->3) -> AWAKE / SLEEPING / ABSENT",
            "• Model 2 (76 B): LogReg (6->1) -> AC ON/OFF (DHT11 EMA/Delta) + Light Hyst.",
            "• Safety Guard: conf >= 0.75 + Closed-Loop Verify (VERIFIED_OFF, Retry <= 2)",
        ],
        edge="#7c3aed", face="#f5f3ff", title_color="#5b21b6"
    )

    draw_subbox(
        ax, 4.82, 0.62, 4.96, 1.12,
        title="Non-Invasive Actuators & Safety (M2, M7 — SN01 Only)",
        lines=[
            "• Servo x2 (AC GPIO 26, Light GPIO 25): Anti-stall 1.5s + PWM Detach + 3s Cooldown",
            "• Manual E-Stop: On-board BOOT Button (GPIO 0, 50 ms) or Serial STOP / RESUME",
        ],
        edge="#d97706", face="#fffbeb", title_color="#92400e"
    )

    # ---------------- COLUMN 3: CLOUD, DASHBOARD, DISCORD ----------------
    draw_box(
        ax, 11.10, 4.25, 3.65, 2.15,
        title="Firebase RTDB (Cloud — M5, E5)",
        lines=[
            "• HTTPS / TLS (GOOGLE_ROOT_CAS)",
            "• Firebase Auth Token (50-min refresh)",
            "• Default-Deny Security Rules (RBAC)",
            "• /nodes/<id> (Latest state)",
            "• /history/<id> (Append-only logs)",
            "• /cmd/<id> (OFF only, polled 1.5s)",
        ],
        edge="#6d28d9", face="#faf5ff", header_face="#6d28d9"
    )

    draw_box(
        ax, 11.10, 1.98, 3.65, 1.65,
        title="Next.js Web Dashboard (UX — M6)",
        lines=[
            "• Live onValue() Multi-Node (SN01-03)",
            "• Color AI Badges + Wasting Banner",
            "• Auth + Operator Remote OFF Control",
            "• Telemetry Logs + CSV Export",
        ],
        edge="#059669", face="#ecfdf5", header_face="#059669"
    )

    draw_box(
        ax, 11.10, 0.45, 3.65, 1.25,
        title="Discord Webhook Alerts (M6)",
        lines=[
            "• HTTPS / TLS (Root CA Verified)",
            "• Wasting / Auto-Off / Door Open",
            "• Device ON-OFF / Hourly Summary",
        ],
        edge="#4f46e5", face="#eef2ff", header_face="#4f46e5"
    )

    # ---------------- ARROWS ----------------
    draw_arrow(
        ax, 3.55, 4.85, 4.60, 4.85,
        label="ESP-NOW\n26B / ACK 13B",
        color="#047857", style="<|-|>", label_offset=(0, 0.42), label_bg="#ecfdf5"
    )
    draw_arrow(
        ax, 3.55, 2.05, 4.60, 3.75,
        label="Multi-Node\n(SN02, SN03)",
        color="#0f766e", style="-|>", ls="--", label_offset=(0.0, -0.45), label_bg="#f0fdfa"
    )
    draw_arrow(
        ax, 10.00, 5.25, 11.05, 5.25,
        label="HTTPS/TLS\nPUT + /cmd",
        color="#6d28d9", style="<|-|>", label_offset=(0, 0.42), label_bg="#faf5ff"
    )
    draw_arrow(
        ax, 12.925, 4.21, 12.925, 3.67,
        label="", color="#059669", style="<|-|>"
    )
    ax.text(
        12.925, 3.94, "onValue() / cmd", ha="center", va="center", fontsize=7.0,
        fontweight="bold", color="#065f46",
        bbox=dict(boxstyle="round,pad=0.14", facecolor="#ffffff", edgecolor="#059669", lw=0.75),
        zorder=7
    )
    draw_arrow(
        ax, 10.00, 1.08, 11.05, 1.08,
        label="HTTPS\nWebhook",
        color="#4f46e5", style="-|>", label_offset=(0, 0.36), label_bg="#eef2ff"
    )

    # Footer caption
    ax.text(
        7.5, 0.14,
        "Note: BLE Scanner permanently disabled (5 wired sensors satisfy M1; reserved for Future Work). Build footprint: RAM 17.6%, Flash 82.1%.",
        ha="center", va="center", fontsize=7.6, style="italic", color="#64748b"
    )

    plt.tight_layout(pad=0.2)
    out_path = "airtomic_architecture.png"
    plt.savefig(out_path, dpi=300, bbox_inches="tight")
    print(f"Generated {out_path} successfully!")


if __name__ == "__main__":
    main()