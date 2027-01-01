#ifndef TETRIS_H
#define TETRIS_H

// 2027-01-01 追加: メニューに落ちものパズル「Tsumiki」を加えるため。
// 他社作品の丸写しを避け、名前・見た目・ブロック構成は独自のものにしている。
// 操作: 左移動 / 右移動 / 落下(一気に下まで) / 回転(時計回り)

#include <Arduino.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include "picoPwmAudio.h"
#include "musics.h"

class Tetris {
public:
    // メインエントリーポイント（ブロッキング呼び出し。戻らない）
    void play(uint8_t rotatePin, uint8_t leftPin, uint8_t rightPin, uint8_t dropPin, Adafruit_SSD1306* display);
    void updateAudio(); // BGM・効果音の進行。Core1から呼ぶ

    static uint32_t loadBest(); // 保存が無ければ0
    static void clearSave();    // 最高スコアを消去。EEPROM.commit()は呼び出し側で行う

private:
    static const int BOARD_W = 8;
    static const int BOARD_H = 15;
    static const uint8_t MAX_CELLS = 4; // 1ブロックの最大マス数

    // EEPROM: 0-1はDino、8-28はgrow_upが使用しているため32番地以降を使う
    static const int SAVE_ADDR = 32; // magic(1) + スコア(4) + チェックサム(1)
    static const uint8_t SAVE_MAGIC = 0x5B;

    enum State : uint8_t { PLAYING, GAMEOVER };
    enum ButtonId : uint8_t { BTN_ROTATE, BTN_LEFT, BTN_RIGHT, BTN_DROP, BTN_COUNT };
    enum Sound : uint8_t { SOUND_NONE, SOUND_LINE, SOUND_GAMEOVER };

    struct Button {
        uint8_t pin;
        bool down;          // 直近の状態
        bool repeatable;    // 長押しで連続入力するか
        uint32_t changedMs; // チャタリング除去用
        uint32_t repeatMs;  // 次に連続入力する時刻
    };

    Adafruit_SSD1306* _display;
    Button _buttons[BTN_COUNT];
    State _state;
    bool _redraw;

    bool _board[BOARD_H][BOARD_W];
    // 操作中のブロック (size四方の枠内の座標 + 枠の左上位置)
    int8_t _cellX[MAX_CELLS];
    int8_t _cellY[MAX_CELLS];
    uint8_t _cellCount;
    uint8_t _size;
    int8_t _px, _py;
    uint8_t _next; // 次のブロックの種類

    uint32_t _score;
    uint32_t _best;
    bool _newRecord;
    uint32_t _lastFallMs;
    uint32_t _gameOverMs;

    // --- オーディオ (volatile はCore0から書いてCore1が読む変数) ---
    volatile bool _bgmOn;
    volatile bool _bgmRewind;
    volatile Sound _soundRequest;
    size_t _bgmIndex;            // 以下はCore1のみが使う
    unsigned long _lastBgmTime;
    Sound _sound;
    uint8_t _soundStep;
    unsigned long _lastSoundTime;

    void newGame();
    void updatePlaying();
    void updateGameOver();
    bool pressed(ButtonId id);
    void spawn();
    bool fits(int px, int py, const int8_t* cellX, const int8_t* cellY) const;
    bool tryMove(int dx, int dy);
    bool tryRotate();
    void lockPiece();
    int clearLines();
    void finishGame();
    void saveBest();
    void render();
    void renderBoard();
    void renderGameOver();
};

void updateTetrisAudioCore1();

#endif // TETRIS_H
