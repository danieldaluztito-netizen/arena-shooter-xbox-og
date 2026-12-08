/*
 * ARENA SHOOTER - port para PS2 (ps2sdk + gsKit)
 *
 * Adaptacoes para o hardware:
 *  - logica identica ao port PSP, num espaco virtual de 480x272 (16:9)
 *    desenhado com escala uniforme dentro de 640x448 (barras pretas, sem
 *    deformar); tudo e sprite colorido do GS (sem texturas, sem VRAM extra)
 *  - lotes de ~192 sprites por DMA para nao estourar a fila do gsKit
 *  - pools de tamanho fixo, sem malloc
 *  - DualShock 2: analogico esquerdo move, analogico DIREITO mira e atira
 *
 * Controles:
 *   Analogico esq. ... mover
 *   Analogico dir. ... mirar e atirar (ou Quadrado/Triangulo/Circulo/X)
 *   R1/R2 ............ mira automatica no inimigo mais proximo + atira
 *   L1/L2 ............ dash
 *   D-pad Esq/Dir .... trocar de arma
 *   START ............ iniciar / pausar / reiniciar
 *   Upgrade .......... D-pad Cima/Baixo + X
 */
#include <tamtypes.h>
#include <kernel.h>
#include <sifrpc.h>
#include <loadfile.h>
#include <libpad.h>
#include <gsKit.h>
#include <dmaKit.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <math.h>
#include <stdint.h>

#define BTN_START    PAD_START
#define BTN_UP       PAD_UP
#define BTN_DOWN     PAD_DOWN
#define BTN_LEFT     PAD_LEFT
#define BTN_RIGHT    PAD_RIGHT
#define BTN_TRIANGLE PAD_TRIANGLE
#define BTN_CIRCLE   PAD_CIRCLE
#define BTN_CROSS    PAD_CROSS
#define BTN_SQUARE   PAD_SQUARE
#define BTN_LTRIGGER (PAD_L1 | PAD_L2)
#define BTN_RTRIGGER (PAD_R1 | PAD_R2)

#define SCR_W 480
#define SCR_H 272
static float g_dt = 1.0f / 60.0f; /* 1/50 em PAL */
#define DT g_dt

#define RGBA(r, g, b, a) (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(g) << 8) | (uint32_t)(r))
#define RGB(r, g, b) RGBA(r, g, b, 255)

enum { MENU, PLAY, UPGRADE, OVER, PAUSE };
enum { T_GRUNT, T_FAST, T_TANK, T_SHOOTER, T_BOSS };

/* ---------- pools de tamanho fixo ---------- */
#define MAX_B 96
#define MAX_EB 48
#define MAX_E 40
#define MAX_PK 12
#define MAX_PART 96
#define MAX_STARS 40

typedef struct { float x, y, vx, vy, dmg, life; uint8_t on; } Bullet;
typedef struct { float x, y, vx, vy, life; uint8_t on; } EBullet;
typedef struct {
	float x, y, hp, mhp, spd, r, flash, t, fire_t, touch;
	uint32_t col;
	int pts;
	uint8_t type, on;
} Enemy;
typedef struct { float x, y, t; uint8_t on; } Pickup;
typedef struct { float x, y, vx, vy, life; uint32_t col; uint8_t on; } Part;
typedef struct { float x, y, z; } Star;

static Bullet bullets[MAX_B];
static EBullet ebullets[MAX_EB];
static Enemy enemies[MAX_E];
static Pickup pickups[MAX_PK];
static Part parts[MAX_PART];
static Star stars[MAX_STARS];

/* ---------- estado do jogo ---------- */
static int state = MENU;
static float px, py, hp, max_hp, speed, dmg_mult, rate_mult, cd;
static float dash_t, dash_cd, dash_cd_max, dashx, dashy, invuln;
static float aimx = 1.0f, aimy = 0.0f;
static int weapon, unlocked;
static int score, best, wave, to_spawn, sel;
static float combo = 1.0f, combo_t, spawn_t, shake, banner;
static int opts[3];
static float ox, oy; /* offset do screen shake (so mundo) */
static unsigned int frame_no;

static const char *WEAPON_NAMES[3] = { "PISTOLA", "ESCOPETA", "METRALHADORA" };
static const char *UPG_NAMES[6] = {
	"DANO +25%", "CADENCIA +20%", "VELOCIDADE +10%",
	"VIDA MAX +25", "DASH MAIS RAPIDO", "CURAR 50%"
};

/* ---------- input ---------- */
typedef struct { unsigned int buttons; float lx, ly, rx, ry; } Pad;
static Pad pad;
static unsigned int btn_prev;
static unsigned int btn_press;

/* ---------- rng (xorshift, bem mais barato que rand()) ---------- */
static uint32_t rng_s = 2463534242u;
static uint32_t rnd32(void) {
	rng_s ^= rng_s << 13;
	rng_s ^= rng_s >> 17;
	rng_s ^= rng_s << 5;
	return rng_s;
}
static float frnd(void) { return (rnd32() >> 8) * (1.0f / 16777216.0f); }
static float frange(float a, float b) { return a + (b - a) * frnd(); }

/* recorde: so durante a sessao (salvar em memory card exige mc libs) */
static void save_best(void) {}

static void rect(float x, float y, float w, float h, uint32_t c);

/* "circulo" barato: 3 retangulos formam um octogono */
static void blob(float x, float y, float r, uint32_t c) {
	rect(x - r, y - r * 0.5f, r * 2, r, c);
	rect(x - r * 0.5f, y - r, r, r * 2, c);
	rect(x - r * 0.8f, y - r * 0.8f, r * 1.6f, r * 1.6f, c);
}

/* fonte 5x7 */
static const char FONT_CHARS[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789:.-+/![]%";
static const uint8_t FONT[][7] = {
	{0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}, /* A */
	{0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}, /* B */
	{0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}, /* C */
	{0x1E,0x11,0x11,0x11,0x11,0x11,0x1E}, /* D */
	{0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}, /* E */
	{0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}, /* F */
	{0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}, /* G */
	{0x11,0x11,0x11,0x1F,0x11,0x11,0x11}, /* H */
	{0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}, /* I */
	{0x07,0x02,0x02,0x02,0x02,0x12,0x0C}, /* J */
	{0x11,0x12,0x14,0x18,0x14,0x12,0x11}, /* K */
	{0x10,0x10,0x10,0x10,0x10,0x10,0x1F}, /* L */
	{0x11,0x1B,0x15,0x15,0x11,0x11,0x11}, /* M */
	{0x11,0x19,0x15,0x13,0x11,0x11,0x11}, /* N */
	{0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}, /* O */
	{0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}, /* P */
	{0x0E,0x11,0x11,0x11,0x15,0x12,0x0D}, /* Q */
	{0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}, /* R */
	{0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}, /* S */
	{0x1F,0x04,0x04,0x04,0x04,0x04,0x04}, /* T */
	{0x11,0x11,0x11,0x11,0x11,0x11,0x0E}, /* U */
	{0x11,0x11,0x11,0x11,0x11,0x0A,0x04}, /* V */
	{0x11,0x11,0x11,0x15,0x15,0x1B,0x11}, /* W */
	{0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}, /* X */
	{0x11,0x11,0x0A,0x04,0x04,0x04,0x04}, /* Y */
	{0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}, /* Z */
	{0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}, /* 0 */
	{0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}, /* 1 */
	{0x0E,0x11,0x01,0x02,0x04,0x08,0x1F}, /* 2 */
	{0x1E,0x01,0x01,0x0E,0x01,0x01,0x1E}, /* 3 */
	{0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}, /* 4 */
	{0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}, /* 5 */
	{0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}, /* 6 */
	{0x1F,0x01,0x02,0x04,0x08,0x08,0x08}, /* 7 */
	{0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}, /* 8 */
	{0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}, /* 9 */
	{0x00,0x04,0x00,0x00,0x00,0x04,0x00}, /* : */
	{0x00,0x00,0x00,0x00,0x00,0x0C,0x0C}, /* . */
	{0x00,0x00,0x00,0x1F,0x00,0x00,0x00}, /* - */
	{0x00,0x04,0x04,0x1F,0x04,0x04,0x00}, /* + */
	{0x01,0x01,0x02,0x04,0x08,0x10,0x10}, /* / */
	{0x04,0x04,0x04,0x04,0x04,0x00,0x04}, /* ! */
	{0x0E,0x08,0x08,0x08,0x08,0x08,0x0E}, /* [ */
	{0x0E,0x02,0x02,0x02,0x02,0x02,0x0E}, /* ] */
	{0x19,0x19,0x02,0x04,0x08,0x13,0x13}, /* % */
};

static void text(float x, float y, const char *s, int sc, uint32_t col) {
	for (; *s; s++, x += 6 * sc) {
		char c = (char)toupper((unsigned char)*s);
		if (c == 0 || c == ' ') continue;
		const char *p = strchr(FONT_CHARS, c);
		if (!p) continue;
		int g = (int)(p - FONT_CHARS);
		for (int r = 0; r < 7; r++) {
			uint8_t row = FONT[g][r];
			int c1 = 0;
			while (c1 < 5) { /* junta pixels vizinhos num unico retangulo */
				if (row & (0x10 >> c1)) {
					int c2 = c1;
					while (c2 < 5 && (row & (0x10 >> c2))) c2++;
					rect(x + c1 * sc, y + r * sc, (c2 - c1) * sc, sc, col);
					c1 = c2;
				} else c1++;
			}
		}
	}
}
static void ctext(float y, const char *s, int sc, uint32_t col) {
	float w = (float)(strlen(s) * 6 - 1) * sc;
	text((SCR_W - w) * 0.5f, y, s, sc, col);
}

static void move_vec(float *mx, float *my) {
	float x = pad.lx, y = pad.ly;
	float l = sqrtf(x * x + y * y);
	if (l > 1.0f) { x /= l; y /= l; }
	*mx = x; *my = y;
}

static void burst(float x, float y, uint32_t col, int n) {
	for (int i = 0; i < MAX_PART && n > 0; i++) {
		if (parts[i].on) continue;
		float a = frnd() * 6.2831853f, s = frange(20, 130);
		parts[i].on = 1; parts[i].x = x; parts[i].y = y;
		parts[i].vx = cosf(a) * s; parts[i].vy = sinf(a) * s;
		parts[i].life = frange(0.2f, 0.5f); parts[i].col = col;
		n--;
	}
}

static void add_bullet(float dx, float dy, float spd, float dmg, float life) {
	for (int i = 0; i < MAX_B; i++) {
		if (bullets[i].on) continue;
		bullets[i].on = 1;
		bullets[i].x = px + dx * 7; bullets[i].y = py + dy * 7;
		bullets[i].vx = dx * spd; bullets[i].vy = dy * spd;
		bullets[i].dmg = dmg * dmg_mult; bullets[i].life = life;
		return;
	}
}

static void fire(void) {
	if (weapon == 0) {
		cd = 0.25f / rate_mult;
		add_bullet(aimx, aimy, 325, 1.0f, 1.3f);
	} else if (weapon == 1) {
		cd = 0.7f / rate_mult;
		for (int i = 0; i < 6; i++) {
			float a = frange(-0.28f, 0.28f), c = cosf(a), s = sinf(a);
			add_bullet(aimx * c - aimy * s, aimx * s + aimy * c, frange(250, 350), 0.7f, 0.45f);
		}
		if (shake < 2) shake = 2;
	} else {
		cd = 0.09f / rate_mult;
		float a = frange(-0.06f, 0.06f), c = cosf(a), s = sinf(a);
		add_bullet(aimx * c - aimy * s, aimx * s + aimy * c, 375, 0.5f, 1.3f);
	}
}

static int spawn_enemy(int type) {
	Enemy *e = NULL;
	for (int i = 0; i < MAX_E; i++) if (!enemies[i].on) { e = &enemies[i]; break; }
	if (!e) return 0;
	memset(e, 0, sizeof(*e));
	e->on = 1; e->type = (uint8_t)type; e->fire_t = 1.5f;
	switch (rnd32() & 3) {
		case 0: e->x = frnd() * SCR_W; e->y = -15; break;
		case 1: e->x = frnd() * SCR_W; e->y = SCR_H + 15; break;
		case 2: e->x = -15; e->y = frnd() * SCR_H; break;
		default: e->x = SCR_W + 15; e->y = frnd() * SCR_H; break;
	}
	float sc = 1.0f + wave * 0.05f;
	switch (type) {
		case T_GRUNT:   e->hp = 2 * sc; e->spd = 55;  e->r = 7;  e->col = RGB(230, 40, 40);   e->pts = 10;  e->touch = 10; break;
		case T_FAST:    e->hp = 1 * sc; e->spd = 105; e->r = 5;  e->col = RGB(255, 150, 0);   e->pts = 15;  e->touch = 8;  break;
		case T_TANK:    e->hp = 8 * sc; e->spd = 30;  e->r = 11; e->col = RGB(150, 50, 200);  e->pts = 30;  e->touch = 20; break;
		case T_SHOOTER: e->hp = 3 * sc; e->spd = 40;  e->r = 7;  e->col = RGB(0, 220, 230);  e->pts = 25;  e->touch = 10; break;
		default:        e->hp = 60 + wave * 8.0f; e->spd = 25; e->r = 20; e->col = RGB(255, 50, 150); e->pts = 300; e->touch = 30; break;
	}
	e->mhp = e->hp;
	return 1;
}

static void next_wave(void) {
	wave++;
	to_spawn = 5 + wave * 2;
	banner = 2.0f;
	spawn_t = 1.0f;
	if (wave == 3) unlocked = 2;
	if (wave == 6) unlocked = 3;
	if (wave % 5 == 0) spawn_enemy(T_BOSS);
}

static void start_game(void) {
	state = PLAY;
	px = SCR_W / 2; py = SCR_H / 2;
	max_hp = 100; hp = max_hp; speed = 130;
	dmg_mult = 1; rate_mult = 1;
	weapon = 0; unlocked = 1;
	dash_cd_max = 1.5f; dash_cd = 0; dash_t = 0; invuln = 0;
	cd = 0; score = 0; combo = 1; combo_t = 0; wave = 0; shake = 0;
	memset(bullets, 0, sizeof(bullets));
	memset(ebullets, 0, sizeof(ebullets));
	memset(enemies, 0, sizeof(enemies));
	memset(pickups, 0, sizeof(pickups));
	memset(parts, 0, sizeof(parts));
	next_wave();
}

static void apply_upgrade(int id) {
	switch (id) {
		case 0: dmg_mult *= 1.25f; break;
		case 1: rate_mult *= 1.2f; break;
		case 2: speed *= 1.1f; break;
		case 3: max_hp += 25; hp = max_hp; break;
		case 4: dash_cd_max = fmaxf(0.4f, dash_cd_max * 0.75f); break;
		default: hp = fminf(max_hp, hp + max_hp * 0.5f); break;
	}
}

static void try_dash(void) {
	if (dash_cd > 0 || dash_t > 0) return;
	float mx, my;
	move_vec(&mx, &my);
	float l = sqrtf(mx * mx + my * my);
	if (l > 0.1f) { dashx = mx / l; dashy = my / l; } else { dashx = aimx; dashy = aimy; }
	dash_t = 0.15f;
	dash_cd = dash_cd_max;
}

static void hurt(float a) {
	if (invuln > 0 || dash_t > 0) return;
	hp -= a; invuln = 0.6f; shake = 6; combo = 1;
	burst(px, py, RGB(0, 220, 255), 12);
	if (hp <= 0) {
		hp = 0; state = OVER;
		if (score > best) { best = score; save_best(); }
	}
}

static void kill_enemy(Enemy *e) {
	e->on = 0;
	score += (int)(e->pts * combo);
	combo = fminf(combo + 0.1f, 5.0f);
	combo_t = 3.0f;
	burst(e->x, e->y, e->col, e->type == T_BOSS ? 40 : 10);
	shake = e->type == T_BOSS ? 10 : 3;
	if (frnd() < 0.12f || e->type == T_BOSS) {
		for (int i = 0; i < MAX_PK; i++) {
			if (!pickups[i].on) { pickups[i].on = 1; pickups[i].x = e->x; pickups[i].y = e->y; pickups[i].t = 8; break; }
		}
	}
}

static void enemy_fire(Enemy *e) {
	float dx = px - e->x, dy = py - e->y;
	float l = sqrtf(dx * dx + dy * dy);
	if (l < 0.001f) l = 1;
	dx /= l; dy /= l;
	int n = e->type == T_BOSS ? 8 : 1;
	float spd = e->type == T_BOSS ? 100 : 120;
	e->fire_t = e->type == T_BOSS ? 1.2f : 2.0f;
	for (int k = 0; k < n; k++) {
		float a = 6.2831853f * k / n + e->t;
		float c = cosf(a), s = sinf(a);
		float vx = n > 1 ? c : dx, vy = n > 1 ? s : dy;
		for (int i = 0; i < MAX_EB; i++) {
			if (ebullets[i].on) continue;
			ebullets[i].on = 1; ebullets[i].x = e->x; ebullets[i].y = e->y;
			ebullets[i].vx = vx * spd; ebullets[i].vy = vy * spd; ebullets[i].life = 4.0f;
			break;
		}
	}
}

static Enemy *nearest_enemy(void) {
	Enemy *best_e = NULL;
	float bd = 1e18f;
	for (int i = 0; i < MAX_E; i++) {
		if (!enemies[i].on) continue;
		float dx = enemies[i].x - px, dy = enemies[i].y - py, d = dx * dx + dy * dy;
		if (d < bd) { bd = d; best_e = &enemies[i]; }
	}
	return best_e;
}

static void update_play(void) {
	float mx, my;
	move_vec(&mx, &my);

	/* mira e disparo */
	float ax = 0, ay = 0;
	int firing = 0;
	if (pad.buttons & BTN_CIRCLE) ax += 1;
	if (pad.buttons & BTN_SQUARE) ax -= 1;
	if (pad.buttons & BTN_CROSS) ay += 1;
	if (pad.buttons & BTN_TRIANGLE) ay -= 1;
	if (pad.rx * pad.rx + pad.ry * pad.ry > 0.25f) { ax = pad.rx; ay = pad.ry; } /* analogico direito */
	if (ax != 0 || ay != 0) {
		float l = sqrtf(ax * ax + ay * ay);
		aimx = ax / l; aimy = ay / l; firing = 1;
	}
	if (pad.buttons & BTN_RTRIGGER) {
		Enemy *n = nearest_enemy();
		if (n) {
			float dx = n->x - px, dy = n->y - py, l = sqrtf(dx * dx + dy * dy);
			if (l > 0.001f) { aimx = dx / l; aimy = dy / l; }
		}
		firing = 1;
	}

	/* movimento / dash */
	if (dash_t > 0) {
		dash_t -= DT;
		px += dashx * 450 * DT; py += dashy * 450 * DT;
		burst(px, py, RGB(100, 230, 255), 1);
	} else {
		px += mx * speed * DT; py += my * speed * DT;
	}
	if (px < 6) px = 6;
	if (px > SCR_W - 6) px = SCR_W - 6;
	if (py < 6) py = 6;
	if (py > SCR_H - 6) py = SCR_H - 6;
	dash_cd = fmaxf(0.0f, dash_cd - DT);
	invuln -= DT;

	cd -= DT;
	if (firing && cd <= 0) fire();

	/* spawn */
	spawn_t -= DT;
	if (to_spawn > 0 && spawn_t <= 0) {
		float r = frnd();
		int t = T_GRUNT;
		if (wave >= 2 && r < 0.25f) t = T_FAST;
		if (wave >= 4 && r < 0.15f) t = T_TANK;
		if (wave >= 3 && r > 0.88f) t = T_SHOOTER;
		if (spawn_enemy(t)) { to_spawn--; spawn_t = fmaxf(0.25f, 1.0f - wave * 0.04f); }
		else spawn_t = 0.2f;
	}

	/* balas do jogador */
	for (int i = 0; i < MAX_B; i++) {
		Bullet *b = &bullets[i];
		if (!b->on) continue;
		b->x += b->vx * DT; b->y += b->vy * DT; b->life -= DT;
		if (b->life <= 0 || b->x < -10 || b->x > SCR_W + 10 || b->y < -10 || b->y > SCR_H + 10) b->on = 0;
	}

	/* balas inimigas */
	for (int i = 0; i < MAX_EB; i++) {
		EBullet *b = &ebullets[i];
		if (!b->on) continue;
		b->x += b->vx * DT; b->y += b->vy * DT; b->life -= DT;
		if (b->life <= 0) { b->on = 0; continue; }
		float dx = b->x - px, dy = b->y - py;
		if (dx * dx + dy * dy < 7 * 7) { b->on = 0; hurt(10); }
	}

	/* inimigos */
	for (int i = 0; i < MAX_E; i++) {
		Enemy *e = &enemies[i];
		if (!e->on) continue;
		e->flash = fmaxf(0.0f, e->flash - DT);
		e->t += DT;
		float dx = px - e->x, dy = py - e->y;
		float dist = sqrtf(dx * dx + dy * dy);
		if (dist < 0.001f) dist = 0.001f;
		if (e->type == T_SHOOTER || e->type == T_BOSS) {
			if (dist > 130) { e->x += dx / dist * e->spd * DT; e->y += dy / dist * e->spd * DT; }
			e->fire_t -= DT;
			if (e->fire_t <= 0) enemy_fire(e);
		} else {
			e->x += dx / dist * e->spd * DT; e->y += dy / dist * e->spd * DT;
		}
		if (dist < e->r + 6) hurt(e->touch);
		for (int j = 0; j < MAX_B; j++) {
			Bullet *b = &bullets[j];
			if (!b->on) continue;
			float bx = b->x - e->x, by = b->y - e->y, rr = e->r + 3;
			if (bx * bx + by * by < rr * rr) {
				b->on = 0; e->hp -= b->dmg; e->flash = 0.08f;
				burst(b->x, b->y, RGB(255, 255, 255), 2);
			}
		}
		if (e->hp <= 0) kill_enemy(e);
	}

	/* pickups */
	for (int i = 0; i < MAX_PK; i++) {
		Pickup *k = &pickups[i];
		if (!k->on) continue;
		k->t -= DT;
		float dx = k->x - px, dy = k->y - py;
		if (dx * dx + dy * dy < 11 * 11) { hp = fminf(max_hp, hp + 20); k->on = 0; burst(k->x, k->y, RGB(60, 255, 60), 8); }
		else if (k->t <= 0) k->on = 0;
	}

	combo_t -= DT;
	if (combo_t <= 0) combo = 1.0f;

	/* fim da onda */
	if (state == PLAY && to_spawn == 0) {
		int alive = 0;
		for (int i = 0; i < MAX_E; i++) alive += enemies[i].on;
		if (!alive) {
			int pool[6] = { 0, 1, 2, 3, 4, 5 };
			for (int i = 5; i > 0; i--) { int j = (int)(rnd32() % (uint32_t)(i + 1)); int t = pool[i]; pool[i] = pool[j]; pool[j] = t; }
			for (int i = 0; i < 3; i++) opts[i] = pool[i];
			sel = 0;
			state = UPGRADE;
		}
	}
}

static void update(void) {
	/* sempre: estrelas, particulas, shake */
	frame_no++;
	for (int i = 0; i < MAX_STARS; i++) {
		stars[i].y += 10.0f * stars[i].z * DT;
		if (stars[i].y > SCR_H) { stars[i].y = 0; stars[i].x = frnd() * SCR_W; }
	}
	shake = fmaxf(0.0f, shake - 15.0f * DT);
	banner = fmaxf(0.0f, banner - DT);
	for (int i = 0; i < MAX_PART; i++) {
		Part *p = &parts[i];
		if (!p->on) continue;
		p->x += p->vx * DT; p->y += p->vy * DT; p->life -= DT;
		if (p->life <= 0) p->on = 0;
	}

	switch (state) {
		case MENU:
		case OVER:
			if (btn_press & BTN_START) start_game();
			break;
		case PLAY:
			if (btn_press & BTN_START) { state = PAUSE; break; }
			if (btn_press & BTN_LTRIGGER) try_dash();
			if (btn_press & BTN_RIGHT) weapon = (weapon + 1) % unlocked;
			if (btn_press & BTN_LEFT) weapon = (weapon + unlocked - 1) % unlocked;
			update_play();
			break;
		case PAUSE:
			if (btn_press & BTN_START) state = PLAY;
			break;
		case UPGRADE:
			if (btn_press & BTN_UP) sel = (sel + 2) % 3;
			if (btn_press & BTN_DOWN) sel = (sel + 1) % 3;
			if (btn_press & BTN_CROSS) {
				apply_upgrade(opts[sel]);
				state = PLAY;
				next_wave();
			}
			break;
	}
}

/* ======================================================================
 * DESENHO
 * ====================================================================== */
static void draw_scene(void) {
	char buf[64];
	int sx = (int)(shake * 2);
	ox = sx ? (frnd() * 2 - 1) * shake : 0;
	oy = sx ? (frnd() * 2 - 1) * shake : 0;

	for (int i = 0; i < MAX_STARS; i++) {
		uint8_t v = (uint8_t)(60 + stars[i].z * 120);
		rect(stars[i].x, stars[i].y, 1 + stars[i].z, 1 + stars[i].z, RGB(v, v, v));
	}

	if (state != MENU) {
		for (int i = 0; i < MAX_PK; i++) {
			if (!pickups[i].on) continue;
			blob(pickups[i].x, pickups[i].y, 5, RGB(60, 220, 60));
			rect(pickups[i].x - 3, pickups[i].y - 1, 6, 2, RGB(255, 255, 255));
			rect(pickups[i].x - 1, pickups[i].y - 3, 2, 6, RGB(255, 255, 255));
		}
		for (int i = 0; i < MAX_E; i++) {
			Enemy *e = &enemies[i];
			if (!e->on) continue;
			blob(e->x, e->y, e->r, e->flash > 0 ? RGB(255, 255, 255) : e->col);
			if (e->hp < e->mhp) {
				float w = e->r * 2;
				rect(e->x - e->r, e->y - e->r - 5, w, 2, RGB(60, 0, 0));
				rect(e->x - e->r, e->y - e->r - 5, w * e->hp / e->mhp, 2, RGB(255, 40, 40));
			}
		}
		for (int i = 0; i < MAX_B; i++)
			if (bullets[i].on) rect(bullets[i].x - 1.5f, bullets[i].y - 1.5f, 3, 3, RGB(255, 230, 40));
		for (int i = 0; i < MAX_EB; i++)
			if (ebullets[i].on) blob(ebullets[i].x, ebullets[i].y, 3, RGB(255, 100, 180));
		for (int i = 0; i < MAX_PART; i++)
			if (parts[i].on) rect(parts[i].x, parts[i].y, 2, 2, parts[i].col);
		if (state != OVER && (invuln <= 0 || ((int)(invuln * 20)) % 2 == 0)) {
			blob(px, py, 6, RGB(0, 220, 255));
			rect(px + aimx * 9 - 2, py + aimy * 9 - 2, 4, 4, RGB(255, 255, 255));
			rect(px + aimx * 13 - 1, py + aimy * 13 - 1, 3, 3, RGB(255, 255, 255));
		}
	}

	ox = 0; oy = 0;

	if (state == MENU) {
		ctext(50, "ARENA SHOOTER", 4, RGB(0, 220, 255));
		ctext(110, "VERSAO PS2", 2, RGB(255, 255, 255));
		snprintf(buf, sizeof(buf), "RECORDE: %d", best);
		ctext(140, buf, 2, RGB(255, 230, 40));
		ctext(175, "ANALOGICO ESQ: MOVER   L1: DASH   D-PAD: TROCAR ARMA", 1, RGB(200, 200, 200));
		ctext(188, "ANALOGICO DIR OU BOTOES: MIRAR E ATIRAR", 1, RGB(200, 200, 200));
		ctext(201, "R1: MIRA AUTOMATICA", 1, RGB(200, 200, 200));
		ctext(230, "PRESSIONE START", 2, (frame_no >> 5) & 1 ? RGB(255, 230, 40) : RGB(255, 255, 255));
		return;
	}

	/* HUD */
	snprintf(buf, sizeof(buf), "PONTOS %d  X%.1f", score, combo);
	text(6, 6, buf, 2, RGB(255, 255, 255));
	snprintf(buf, sizeof(buf), "ONDA %d  RECORDE %d", wave, best);
	text(6, 24, buf, 1, RGB(200, 200, 200));
	text(6, SCR_H - 16, WEAPON_NAMES[weapon], 2, RGB(255, 230, 40));
	rect(SCR_W - 116, 6, 110, 8, RGB(64, 0, 0));
	rect(SCR_W - 116, 6, 110 * hp / max_hp, 8, RGB(230, 40, 40));
	rect(SCR_W - 116, 17, 110, 3, RGB(20, 40, 50));
	rect(SCR_W - 116, 17, 110 * (1.0f - dash_cd / dash_cd_max), 3, RGB(0, 220, 255));

	if (banner > 0 && state == PLAY) {
		snprintf(buf, sizeof(buf), wave % 5 == 0 ? "CHEFE - ONDA %d" : "ONDA %d", wave);
		ctext(60, buf, 3, RGB(255, 255, 255));
	}
	if (state == PAUSE) {
		rect(0, 0, SCR_W, SCR_H, RGBA(0, 0, 0, 120));
		ctext(120, "PAUSADO", 3, RGB(255, 255, 255));
	}
	if (state == UPGRADE) {
		rect(0, 0, SCR_W, SCR_H, RGBA(0, 0, 0, 150));
		snprintf(buf, sizeof(buf), "ONDA %d COMPLETA", wave);
		ctext(50, buf, 3, RGB(255, 230, 40));
		ctext(85, "ESCOLHA UM UPGRADE (CIMA/BAIXO + X)", 1, RGB(200, 200, 200));
		for (int i = 0; i < 3; i++) {
			uint32_t c = i == sel ? RGB(0, 220, 255) : RGB(180, 180, 180);
			if (i == sel) rect(60, 115 + i * 40, SCR_W - 120, 28, RGBA(0, 120, 160, 120));
			ctext(122 + i * 40, UPG_NAMES[opts[i]], 2, c);
		}
	}
	if (state == OVER) {
		rect(0, 0, SCR_W, SCR_H, RGBA(0, 0, 0, 150));
		ctext(80, "GAME OVER", 4, RGB(230, 40, 40));
		snprintf(buf, sizeof(buf), "PONTOS %d  ONDA %d", score, wave);
		ctext(130, buf, 2, RGB(255, 255, 255));
		snprintf(buf, sizeof(buf), "RECORDE %d", best);
		ctext(155, buf, 2, RGB(255, 230, 40));
		ctext(205, "START PARA JOGAR DE NOVO", 2, RGB(255, 255, 255));
	}
}


/* ======================================================================
 * PLATAFORMA PS2 (gsKit + libpad)
 * ====================================================================== */
static GSGLOBAL *gs;
static float g_scale = 1.0f, g_offx, g_offy;
static int rect_count;
static char padBuf[256] __attribute__((aligned(64)));

static u64 col64(uint32_t c) {
	unsigned r = c & 255, g = (c >> 8) & 255, b = (c >> 16) & 255, a = (c >> 24) & 255;
	return GS_SETREG_RGBAQ(r, g, b, a >= 255 ? 0x80 : (a >> 1), 0);
}

static void rect(float x, float y, float w, float h, uint32_t c) {
	x += ox; y += oy;
	float x1 = g_offx + x * g_scale, y1 = g_offy + y * g_scale;
	gsKit_prim_sprite(gs, x1, y1, x1 + w * g_scale, y1 + h * g_scale, 1, col64(c));
	if (++rect_count >= 192) { /* esvazia a fila do gsKit em lotes */
		gsKit_queue_exec(gs);
		rect_count = 0;
	}
}

static void gs_setup(void) {
	gs = gsKit_init_global();
	gs->PSM = GS_PSM_CT32;
	gs->PSMZ = GS_PSMZ_16S;
	gs->ZBuffering = GS_SETTING_OFF;
	gs->DoubleBuffering = GS_SETTING_ON;
	gs->PrimAlphaEnable = GS_SETTING_ON;
	dmaKit_init(D_CTRL_RELE_OFF, D_CTRL_MFD_OFF, D_CTRL_STS_UNSPEC, D_CTRL_STD_OFF, D_CTRL_RCYC_8, 1 << DMA_CHANNEL_GIF);
	dmaKit_chan_init(DMA_CHANNEL_GIF);
	gsKit_init_screen(gs);
	gsKit_mode_switch(gs, GS_ONESHOT);
	gsKit_set_test(gs, GS_ZTEST_OFF);

	float sx = gs->Width / (float)SCR_W, sy = gs->Height / (float)SCR_H;
	g_scale = sx < sy ? sx : sy;
	g_offx = (gs->Width - SCR_W * g_scale) * 0.5f;
	g_offy = (gs->Height - SCR_H * g_scale) * 0.5f;
	if (gs->Mode == GS_MODE_PAL) g_dt = 1.0f / 50.0f;
}

static void wait_pad_ready(void) {
	for (int i = 0; i < 20000; i++) { /* limitado: sem controle nao trava */
		int st = padGetState(0, 0);
		if (st == PAD_STATE_STABLE || st == PAD_STATE_FINDCTP1) return;
	}
}

static void init_pad(void) {
	SifInitRpc(0);
	SifLoadModule("rom0:SIO2MAN", 0, NULL);
	SifLoadModule("rom0:PADMAN", 0, NULL);
	padInit(0);
	padPortOpen(0, 0, padBuf);
	wait_pad_ready();
	padSetMainMode(0, 0, PAD_MMODE_DUALSHOCK, PAD_MMODE_LOCK);
	wait_pad_ready();
}

static float stick(unsigned char v) {
	float f = ((int)v - 128) / 128.0f;
	return fabsf(f) < 0.25f ? 0.0f : f;
}

static void poll_pad(void) {
	struct padButtonStatus b;
	pad.buttons = 0; pad.lx = pad.ly = pad.rx = pad.ry = 0;
	int st = padGetState(0, 0);
	if (st != PAD_STATE_STABLE && st != PAD_STATE_FINDCTP1) return;
	if (padRead(0, 0, &b) == 0) return;
	pad.buttons = 0xffff ^ b.btns; /* libpad: bit 1 = solto */
	pad.lx = stick(b.ljoy_h); pad.ly = stick(b.ljoy_v);
	pad.rx = stick(b.rjoy_h); pad.ry = stick(b.rjoy_v);
}

static void render(void) {
	gsKit_clear(gs, GS_SETREG_RGBAQ(0, 0, 0, 0x80, 0));
	rect_count = 0;
	gsKit_prim_sprite(gs, g_offx, g_offy, g_offx + SCR_W * g_scale, g_offy + SCR_H * g_scale, 0,
		GS_SETREG_RGBAQ(13, 13, 26, 0x80, 0));
	draw_scene();
	gsKit_queue_exec(gs);
	gsKit_sync_flip(gs);
}

int main(void) {
	init_pad();
	gs_setup();
	for (int i = 0; i < MAX_STARS; i++) {
		stars[i].x = frnd() * SCR_W; stars[i].y = frnd() * SCR_H; stars[i].z = frange(0.2f, 1.0f);
	}
	for (;;) {
		poll_pad();
		btn_press = pad.buttons & ~btn_prev;
		btn_prev = pad.buttons;
		if (btn_press & BTN_START) rng_s ^= (frame_no + 1u) * 2654435761u; /* semente */
		if (!rng_s) rng_s = 2463534242u;
		update();
		render();
	}
	return 0;
}
