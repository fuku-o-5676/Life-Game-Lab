// 2027-01-01 追加: 落ちものパズル「Tsumiki」本体。経緯と操作は tetris.h を参照。
#include "tetris.h"
#include <EEPROM.h>

// Life-Game-Lab.inoで定義されているグローバルオーディオインスタンスを参照
extern PicoPwmAudio audio;

namespace {

// --- 画面配置 (128x64 横持ち) ---
const int CELL = 4;      // 1マスの間隔(px)。ブロックは3x3で描き、1pxを隙間にする
const int BOARD_X = 2;   // 盤面左上
const int BOARD_Y = 2;
const int PANEL_X = 44;  // 右側の情報欄

// --- 速度・入力 ---
const uint32_t FALL_MS = 500;         // 落下間隔 (一定)
const uint32_t DEBOUNCE_MS = 20;
const uint32_t REPEAT_DELAY_MS = 250; // 左右の長押しで連続移動を始めるまで
const uint32_t REPEAT_RATE_MS = 100;
const uint32_t RETRY_GUARD_MS = 1000; // 回転の連打でそのまま再開しないための待ち時間

// 同時に消した行数ごとの得点
const uint32_t LINE_SCORE[] = {0, 100, 300, 500, 800};

// ブロック定義。size四方の枠の中で回転する。
// 8列の盤面で遊びやすいように、3マスと4マスを混ぜた独自の7種類にしている。
struct Piece {
    uint8_t size;
    uint8_t count;
    int8_t x[4];
    int8_t y[4];
};

const Piece PIECES[] = {
    {3, 3, {0, 1, 2},    {1, 1, 1}},    // 直線3
    {2, 3, {0, 0, 1},    {0, 1, 1}},    // かぎ3
    {4, 4, {0, 1, 2, 3}, {1, 1, 1, 1}}, // 直線4
    {2, 4, {0, 1, 0, 1}, {0, 0, 1, 1}}, // 四角
    {3, 4, {1, 0, 1, 2}, {0, 1, 1, 1}}, // T
    {3, 4, {2, 0, 1, 2}, {0, 1, 1, 1}}, // L
    {3, 4, {0, 0, 1, 2}, {0, 1, 1, 1}}, // J
};
const uint8_t PIECE_COUNT = sizeof(PIECES) / sizeof(PIECES[0]);

// --- 効果音 ---
const uint16_t LINE_NOTES[] = {784, 1047, 1319};
const uint16_t GAMEOVER_NOTES[] = {392, 330, 262, 196};

// Core1が参照する動作中のインスタンス
Tetris* volatile g_currentTetris = nullptr;

} // namespace

// Core1 (loop1) から呼び出されるグローバル関数
void updateTetrisAudioCore1() {
    Tetris* game = g_currentTetris;
    if (game != nullptr) {
        game->updateAudio();
    }
}

void Tetris::play(uint8_t rotatePin, uint8_t leftPin, uint8_t rightPin, uint8_t dropPin, Adafruit_SSD1306* display) {
    _display = display;

    const uint8_t pins[BTN_COUNT] = {rotatePin, leftPin, rightPin, dropPin};
    for (int i = 0; i < BTN_COUNT; i++) {
        // 開始時点で押されているボタンは、一度離すまで反応させない
        _buttons[i] = {pins[i], digitalRead(pins[i]) == LOW, false, millis(), 0};
    }

    // メニューを操作した時間を種にする (0は無視されるので1以上にする)
    randomSeed(micros() | 1);
    _best = loadBest();
    _sound = SOUND_NONE;
    newGame();
    g_currentTetris = this; // 初期化が終わってからCore1に公開する

    while (true) {
        if (_state == PLAYING) {
            updatePlaying();
        } else {
            updateGameOver();
        }
        if (_redraw) {
            _redraw = false;
            render();
        }
        delay(5);
    }
}

void Tetris::newGame() {
    memset(_board, 0, sizeof(_board));
    _score = 0;
    _newRecord = false;
    _state = PLAYING;
    _next = random(PIECE_COUNT);
    spawn();
    _lastFallMs = millis();
    _soundRequest = SOUND_NONE;
    _bgmRewind = true;
    _bgmOn = true;
}

// -------------------------------------------------------------
// 入力
// -------------------------------------------------------------
// 押した瞬間にtrue。左右は長押しの間も一定間隔でtrueになる
bool Tetris::pressed(ButtonId id) {
    Button& b = _buttons[id];
    bool down = digitalRead(b.pin) == LOW;
    uint32_t now = millis();

    if (down != b.down && now - b.changedMs >= DEBOUNCE_MS) {
        b.down = down;
        b.changedMs = now;
        b.repeatable = down && (id == BTN_LEFT || id == BTN_RIGHT);
        b.repeatMs = now + REPEAT_DELAY_MS;
        return down;
    }
    if (b.down && b.repeatable && (int32_t)(now - b.repeatMs) >= 0) {
        b.repeatMs = now + REPEAT_RATE_MS;
        return true;
    }
    return false;
}

void Tetris::updatePlaying() {
    if (pressed(BTN_LEFT) && tryMove(-1, 0)) _redraw = true;
    if (pressed(BTN_RIGHT) && tryMove(1, 0)) _redraw = true;
    if (pressed(BTN_ROTATE) && tryRotate()) _redraw = true;

    if (pressed(BTN_DROP)) {
        while (tryMove(0, 1)) {}
        lockPiece();
        return;
    }

    if (millis() - _lastFallMs >= FALL_MS) {
        _lastFallMs = millis();
        if (tryMove(0, 1)) {
            _redraw = true;
        } else {
            lockPiece();
        }
    }
}

void Tetris::updateGameOver() {
    bool retry = pressed(BTN_ROTATE);
    // 他のボタンも状態だけは追従させる (再開直後の誤入力防止)
    pressed(BTN_LEFT);
    pressed(BTN_RIGHT);
    pressed(BTN_DROP);

    if (retry && millis() - _gameOverMs >= RETRY_GUARD_MS) {
        newGame();
    }
}

// -------------------------------------------------------------
// ゲームロジック
// -------------------------------------------------------------
void Tetris::spawn() {
    const Piece& piece = PIECES[_next];
    _next = random(PIECE_COUNT);

    _size = piece.size;
    _cellCount = piece.count;
    int minY = _size;
    for (int i = 0; i < _cellCount; i++) {
        _cellX[i] = piece.x[i];
        _cellY[i] = piece.y[i];
        minY = min(minY, (int)piece.y[i]);
    }
    _px = (BOARD_W - _size) / 2;
    _py = -minY; // ブロックの一番上が盤面の最上段になる位置
    _redraw = true;

    if (!fits(_px, _py, _cellX, _cellY)) {
        finishGame();
    }
}

// 盤面より上(y<0)は空きとして扱う
bool Tetris::fits(int px, int py, const int8_t* cellX, const int8_t* cellY) const {
    for (int i = 0; i < _cellCount; i++) {
        int x = px + cellX[i];
        int y = py + cellY[i];
        if (x < 0 || x >= BOARD_W || y >= BOARD_H) return false;
        if (y >= 0 && _board[y][x]) return false;
    }
    return true;
}

bool Tetris::tryMove(int dx, int dy) {
    if (!fits(_px + dx, _py + dy, _cellX, _cellY)) return false;
    _px += dx;
    _py += dy;
    return true;
}

bool Tetris::tryRotate() {
    int8_t rx[MAX_CELLS] = {0};
    int8_t ry[MAX_CELLS] = {0};
    for (int i = 0; i < _cellCount; i++) {
        rx[i] = _size - 1 - _cellY[i];
        ry[i] = _cellX[i];
    }

    // 壁や積んだブロックに当たる場合は、左右にずらして回せる位置を探す
    const int8_t kicks[] = {0, -1, 1, -2, 2};
    for (int8_t kick : kicks) {
        if (fits(_px + kick, _py, rx, ry)) {
            _px += kick;
            memcpy(_cellX, rx, sizeof(rx));
            memcpy(_cellY, ry, sizeof(ry));
            return true;
        }
    }
    return false;
}

void Tetris::lockPiece() {
    bool overflow = false;
    for (int i = 0; i < _cellCount; i++) {
        int y = _py + _cellY[i];
        if (y < 0) {
            overflow = true;
        } else {
            _board[y][_px + _cellX[i]] = true;
        }
    }
    _redraw = true;
    if (overflow) {
        finishGame();
        return;
    }

    int lines = clearLines();
    if (lines > 0) {
        _score += LINE_SCORE[lines];
        _soundRequest = SOUND_LINE;
    }
    spawn();
    _lastFallMs = millis();
}

// そろった行を消して上の行を詰め、消した行数を返す
int Tetris::clearLines() {
    int dst = BOARD_H - 1;
    int cleared = 0;
    for (int src = BOARD_H - 1; src >= 0; src--) {
        bool full = true;
        for (int x = 0; x < BOARD_W; x++) {
            if (!_board[src][x]) full = false;
        }
        if (full) {
            cleared++;
            continue;
        }
        if (dst != src) memcpy(_board[dst], _board[src], sizeof(_board[0]));
        dst--;
    }
    for (; dst >= 0; dst--) {
        memset(_board[dst], 0, sizeof(_board[0]));
    }
    return cleared;
}

void Tetris::finishGame() {
    _state = GAMEOVER;
    _redraw = true;
    _bgmOn = false;

    _newRecord = _score > _best;
    if (_newRecord) {
        _best = _score;
        saveBest(); // 書き込み中は音が止まるので、効果音より先に保存する
    }
    _soundRequest = SOUND_GAMEOVER;
    _gameOverMs = millis();
}

// -------------------------------------------------------------
// 最高スコアの保存
// -------------------------------------------------------------
uint32_t Tetris::loadBest() {
    if (EEPROM.read(SAVE_ADDR) != SAVE_MAGIC) return 0;

    uint32_t score = 0;
    uint8_t sum = 0;
    for (int i = 0; i < 4; i++) {
        uint8_t d = EEPROM.read(SAVE_ADDR + 1 + i);
        score |= (uint32_t)d << (8 * i);
        sum ^= d;
    }
    return EEPROM.read(SAVE_ADDR + 5) == sum ? score : 0;
}

void Tetris::saveBest() {
    uint8_t sum = 0;
    EEPROM.write(SAVE_ADDR, SAVE_MAGIC);
    for (int i = 0; i < 4; i++) {
        uint8_t d = (_best >> (8 * i)) & 0xFF;
        EEPROM.write(SAVE_ADDR + 1 + i, d);
        sum ^= d;
    }
    EEPROM.write(SAVE_ADDR + 5, sum);
    EEPROM.commit();
}

void Tetris::clearSave() {
    EEPROM.write(SAVE_ADDR, 0);
}

// -------------------------------------------------------------
// オーディオ (Core1で実行。BGMの進行方式は village.cpp と同じ)
// -------------------------------------------------------------
void Tetris::updateAudio() {
    unsigned long currentMillis = millis();

    // BGM進行
    if (_bgmRewind) {
        _bgmRewind = false;
        _bgmIndex = 0;
        _lastBgmTime = currentMillis;
    }
    if (_bgmOn) {
        const NoteEvent& note = midi_score_tetris[_bgmIndex];
        if (currentMillis - _lastBgmTime >= note.delay_ms) {
            if (note.freq > 0) {
                audio.writeTone(note.freq, note.sustain_ms);
            }
            _lastBgmTime = currentMillis;
            _bgmIndex = (_bgmIndex + 1) % MIDI_SCORE_LENGTH_tetris;
        }
    }

    // 効果音の割り込み
    Sound request = _soundRequest;
    if (request != SOUND_NONE) {
        _soundRequest = SOUND_NONE;
        _sound = request;
        _soundStep = 0;
        _lastSoundTime = currentMillis - 1000; // 1音目はすぐ鳴らす
    }
    if (_sound != SOUND_NONE) {
        bool isLine = (_sound == SOUND_LINE);
        const uint16_t* notes = isLine ? LINE_NOTES : GAMEOVER_NOTES;
        uint8_t count = isLine ? 3 : 4;
        uint32_t interval = isLine ? 60 : 200;

        if (currentMillis - _lastSoundTime >= interval) {
            _lastSoundTime = currentMillis;
            audio.writeTone(notes[_soundStep], interval);
            if (++_soundStep >= count) _sound = SOUND_NONE;
        }
    }
}

// -------------------------------------------------------------
// 描画
// -------------------------------------------------------------
void Tetris::render() {
    _display->clearDisplay();
    _display->setTextColor(SSD1306_WHITE);
    _display->setTextSize(1);

    if (_state == PLAYING) {
        renderBoard();
    } else {
        renderGameOver();
    }
    _display->display();
}

void Tetris::renderBoard() {
    // 壁と床
    const int right = BOARD_X + BOARD_W * CELL;
    const int bottom = BOARD_Y + BOARD_H * CELL;
    _display->drawFastVLine(BOARD_X - 2, BOARD_Y, BOARD_H * CELL + 1, SSD1306_WHITE);
    _display->drawFastVLine(right, BOARD_Y, BOARD_H * CELL + 1, SSD1306_WHITE);
    _display->drawFastHLine(BOARD_X - 2, bottom, BOARD_W * CELL + 3, SSD1306_WHITE);

    // 積んだブロックは中抜き、操作中のブロックは塗りつぶし
    for (int y = 0; y < BOARD_H; y++) {
        for (int x = 0; x < BOARD_W; x++) {
            if (_board[y][x]) {
                _display->drawRect(BOARD_X + x * CELL, BOARD_Y + y * CELL, CELL - 1, CELL - 1, SSD1306_WHITE);
            }
        }
    }
    for (int i = 0; i < _cellCount; i++) {
        int y = _py + _cellY[i];
        if (y < 0) continue;
        _display->fillRect(BOARD_X + (_px + _cellX[i]) * CELL, BOARD_Y + y * CELL, CELL - 1, CELL - 1, SSD1306_WHITE);
    }

    // 次のブロック (左上に詰めて表示)
    _display->setCursor(PANEL_X, 0);
    _display->print("NEXT");
    const Piece& next = PIECES[_next];
    int minX = next.size;
    int minY = next.size;
    for (int i = 0; i < next.count; i++) {
        minX = min(minX, (int)next.x[i]);
        minY = min(minY, (int)next.y[i]);
    }
    for (int i = 0; i < next.count; i++) {
        _display->fillRect(PANEL_X + (next.x[i] - minX) * CELL, 11 + (next.y[i] - minY) * CELL,
                           CELL - 1, CELL - 1, SSD1306_WHITE);
    }

    _display->setCursor(PANEL_X, 24);
    _display->print("SCORE");
    _display->setCursor(PANEL_X, 33);
    _display->print(_score);
    _display->setCursor(PANEL_X, 45);
    _display->print("BEST");
    _display->setCursor(PANEL_X, 54);
    _display->print(_best);
}

void Tetris::renderGameOver() {
    _display->setTextSize(2);
    _display->setCursor(10, 2);
    _display->print("GAME OVER");

    _display->setTextSize(1);
    _display->setCursor(10, 24);
    _display->print("SCORE: ");
    _display->print(_score);
    _display->setCursor(10, 34);
    _display->print("BEST : ");
    _display->print(_best);
    if (_newRecord) {
        _display->setCursor(10, 44);
        _display->print("NEW RECORD!");
    }
    _display->setCursor(10, 56);
    _display->print("PRESS SELECT");
}
