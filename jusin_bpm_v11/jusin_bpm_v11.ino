#include <Arduino.h>

const int IR_RX_PIN = A2;  // 指揮者からの受信ピン
const int IR_TX_PIN = 11;  // 指揮者への返送ピン

const int BIT_TIME = 20;
const int IR_THRESHOLD = 300;     
const bool IR_ACTIVE_LOW = true; 

const int TEMPO_WINDOW  = 4;  // 移動平均ウィンドウ幅
const int COUNTIN_BEATS = 8;  // カウントインの拍数 

unsigned long beatTimestamps[TEMPO_WINDOW];
int tsHead        = 0;
int receivedCount = 0;

bool countinDone         = false;
unsigned long avgBeatInterval_us = 0;
unsigned long lastSendTime_us    = 0;
int currentBeat   = 0;
int countinReceived = 0;

const int COUNTIN_SEQ[COUNTIN_BEATS] = {7, 6, 5, 4, 3, 2, 1, 0};

// ── かえるのうた 楽譜データ ───────────────────────────────────────
// 4/4拍子、8小節、1拍=四分音符 → 合計32拍分のイベント列で表現する
//
// 音名定数（Processing連携時の音階番号として使用）
//   REST=-1: 休符または前の音の延長（拍頭に新しい発音なし）
//   DO=0 RE=1 MI=2 FA=3 SOL=4 LA=5
//
// 裏拍配列（BEAT_BACK）: 八分音符が続く拍の「拍裏」の音
//   NO_BACK=-2: 裏拍なし（四分音符以上）
//
// 【楽譜対応表】
//   小節1: ド レ ミ ファ               （四分×4）
//   小節2: ミ レ ド○                  （四分 四分 二分）
//   小節3: ミ ファ ソ ラ               （四分×4）
//   小節4: ソ ファ ミ○                （四分 四分 二分）
//   小節5: ド□ ド□                   （四分 休符 四分 休符）
//   小節6: ド□ ド□                   （四分 休符 四分 休符）
//   小節7: ド↓ド レ↓レ ミ↓ミ ファ↓ファ  （八分×8）
//   小節8: ミ レ ド○                  （四分 四分 二分）

#define REST    -1   // 休符・延長（拍頭に発音なし）
#define NO_BACK -2   // 裏拍なし

const int SCORE_LEN = 32; // 8小節 × 4拍

// 拍頭の音（REST=休符または延長）
const int BEAT_NOTE[SCORE_LEN] = {
  // 小節1: ド レ ミ ファ
  0, 1, 2, 3,
  // 小節2: ミ レ ド(二分)→拍4は延長
  2, 1, 0, REST,
  // 小節3: ミ ファ ソ ラ
  2, 3, 4, 5,
  // 小節4: ソ ファ ミ(二分)→拍4は延長
  4, 3, 2, REST,
  // 小節5: ド 休 ド 休
  0, REST, 0, REST,
  // 小節6: ド 休 ド 休
  0, REST, 0, REST,
  // 小節7: 八分×8（拍頭音）
  0, 1, 2, 3,
  // 小節8: ミ レ ド(二分)→拍4は延長
  2, 1, 0, REST
};

// 裏拍の音（NO_BACK=-2: 裏拍なし、八分音符の後半のみ値を持つ）
const int BEAT_BACK[SCORE_LEN] = {
  // 小節1〜6: 四分・二分・休符のみ → 裏拍なし
  NO_BACK, NO_BACK, NO_BACK, NO_BACK,
  NO_BACK, NO_BACK, NO_BACK, NO_BACK,
  NO_BACK, NO_BACK, NO_BACK, NO_BACK,
  NO_BACK, NO_BACK, NO_BACK, NO_BACK,
  NO_BACK, NO_BACK, NO_BACK, NO_BACK,
  NO_BACK, NO_BACK, NO_BACK, NO_BACK,
  // 小節7: 八分音符 → 各拍に裏拍あり（ド レ ミ ファ）
  0, 1, 2, 3,
  // 小節8: 裏拍なし
  NO_BACK, NO_BACK, NO_BACK, NO_BACK
};

// 音名文字列（シリアル表示用）
const char* NOTE_NAME[] = {"ド", "レ", "ミ", "ファ", "ソ", "ラ"};

int scoreIndex = 0;

void printBeatWithNote(int beatNum, int score) { 
  int note = BEAT_NOTE[score];
  int back = BEAT_BACK[score];

  if (note == REST) {
    // 延長・休符: 拍番号のみ
    Serial.print("Received Beat: ");
    Serial.println(beatNum);
  } else {

    Serial.print("Received Beat: ");
    Serial.print(beatNum);
    Serial.print("  ");
    Serial.println(NOTE_NAME[note]);

    Serial.print("NOTE,");　　// <-（追加）Processingに表拍の音を送信
    Serial.println(note);
  } 

  if (back != NO_BACK) {
    if (avgBeatInterval_us > 0) {
      delay(avgBeatInterval_us / 2000UL);
    } 

    Serial.println(NOTE_NAME[back]);

    Serial.print("NOTE,");  //　<-（追加）Processingに裏拍の音を送信
    Serial.println(back);
  } 
}

// ─────────────────────────────────────────────────────────────────

void setup() {
  Serial.begin(9600);
  pinMode(IR_RX_PIN, INPUT);
  pinMode(IR_TX_PIN, OUTPUT);
  digitalWrite(IR_TX_PIN, LOW);
  Serial.println("Performer Initialized. Waiting for IR signal...");

  // 修正：以前はここで while(!isIRDetected()) によりスタートビットを検出していたが、
  //       検出後の Serial.println で時間を消費し、runCountIn() 内の2回目の
  //       while がまだHIGHのままのビート7途中で通過 → パケット終了後にサンプリングして
  //       0と誤デコードし、以降ずっと位相がズレていた。
  //       検出は runCountIn() 内の while 一箇所に統一し、待機状態で立ち上がりを捕捉する。

  // カウントインフェーズ（loop開始前に完了させる）
  runCountIn();
}

// 自分がAck送信中(LED点灯中)かどうかのフラグ
// 送信中は受信判定(isIRDetected)を必ずfalseにし、自分の発光・反射を誤検知しない
volatile bool isTransmitting = false;

// ── アナログ受信判定 ──────────────────────────────────────────────
bool isIRDetected() {
  // 自分が送信中は、自分の光の反射をスタートビットとして誤検知しないよう
  // 強制的に「信号なし」を返す
  if (isTransmitting) {
    return false;
  }

  int raw = analogRead(IR_RX_PIN);

  if (IR_ACTIVE_LOW) {
    return raw < IR_THRESHOLD;
  } else {
    return raw > IR_THRESHOLD;
  }
}

// ── 3bitパケット受信 ──────────────────────────────────────────────
int receiveIRPacket() {
  // 修正：初期値は0。7(0b111)で初期化すると |= ではビットを下げられず常に7を返す
  int decodedBeat = 0;
  // スタートビット検出後、1.5ビット分待って最初のデータビット中央へ移動
  // （-2msしてサンプリング群がビット中央に来るよう微調整）
  delay(BIT_TIME + (BIT_TIME / 2) - 2);
  for (int i = 2; i >= 0; i--) {
    // 修正：ビット中央付近で3回サンプリングして多数決を取る。
    //       立ち下がりエッジやノイズで1点が滑っても正しく読めるようにする。
    int high = 0;
    for (int s = 0; s < 3; s++) {
      if (isIRDetected()) high++;
      if (s < 2) delay(2);
    }
    int bitVal = (high >= 2) ? 1 : 0;
    decodedBeat |= (bitVal << i);
    delay(BIT_TIME - 4); // サンプリングで消費した4msを差し引いて次ビット中央へ
  }
  return decodedBeat;
}

// ── 3bitパケット送信（Ack返送用）─────────────────────────────────
// 設計書§2.2.2: 演奏者→指揮者の返信は赤外線
void sendIRPacket(int data) {
  // 送信開始：受信判定を停止する
  isTransmitting = true;

  // スタートビット
  digitalWrite(IR_TX_PIN, HIGH);
  delay(BIT_TIME);
  // データビット
  for (int i = 2; i >= 0; i--) {
    int bitVal = (data >> i) & 0x01;
    digitalWrite(IR_TX_PIN, bitVal);
    delay(BIT_TIME);
  }
  // ストップビット
  digitalWrite(IR_TX_PIN, LOW);

  // 送信直後は自分のTX光でRXセンサー(A2)が飽和し、HIGHのまま張り付きやすい。
  // 固定待ちではなく、実際にA2がLOW(非検出)へ戻るのを確認してから受信を再開する。
  // ※isTransmitting中はisIRDetected()がfalseを返すので、ここはanalogReadで直接判定する。
  unsigned long recoverStart = millis();
  while (true) {
    int raw = analogRead(IR_RX_PIN);
    bool stillHigh = IR_ACTIVE_LOW ? (raw < IR_THRESHOLD) : (raw > IR_THRESHOLD);
    if (!stillHigh) break;            // LOWへ戻った
    if (millis() - recoverStart > 300) break; // 安全タイムアウト
  }
  delay(10); // 余韻が消えるまでの余裕
  isTransmitting = false;
}

// ── リングバッファ更新 & 移動平均再計算 ──────────────────────────
// 設計書§3.2.6.3: Lavg = (1/n) * Σ Li
void updateTempo(unsigned long now_us) {
  beatTimestamps[tsHead] = now_us;
  tsHead = (tsHead + 1) % TEMPO_WINDOW;

  if (receivedCount < TEMPO_WINDOW) {
    receivedCount++;
  }

  if (receivedCount == TEMPO_WINDOW) {
    int oldest = tsHead;
    int newest = (tsHead + TEMPO_WINDOW - 1) % TEMPO_WINDOW;
    unsigned long span = beatTimestamps[newest] - beatTimestamps[oldest];
    avgBeatInterval_us = span / (TEMPO_WINDOW - 1);
  }
}

//-----------------------カウントイン---------------------------------------------
//            ※テスト用のプログラムが書いてあります．消してください．
//             レイテンシ補正のテストはprocessing側で表示
//              githubの機能機能確認
void runCountIn() {
  countinReceived = 0;

  while (countinReceived < COUNTIN_BEATS) {

    unsigned long stuckStart = millis();
    while (isIRDetected()) { 
      if (millis() - stuckStart > 1000) {
        stuckStart = millis();
      }
    }
    while (!isIRDetected()) {} // スタートビットを待機

    // 
    unsigned long startBitTime_us = micros();  //スタートビット検知時間

    int received = receiveIRPacket();
    
    unsigned long latency_ms = (micros() - startBitTime_us) / 1000UL;    //<-テスト用なので後に消す

    if (received == 7) {
      countinReceived    = 0;
      receivedCount      = 0;
      tsHead             = 0;
      avgBeatInterval_us = 0;
    }

    int expected = COUNTIN_SEQ[countinReceived];
    if (received != expected) {
      countinReceived    = 0;
      receivedCount      = 0;
      tsHead             = 0;
      avgBeatInterval_us = 0;
      continue;
    }

    updateTempo(startBitTime_us);     //テンポ計算

    int beatNum = COUNTIN_BEATS - 1 - countinReceived;
    currentBeat = (beatNum + 1) % 8;
    lastSendTime_us = startBitTime_us
    countinReceived++;

    Serial.print("LATENCY_INFO: Beat="); Serial.print(beatNum + 1);          //<-テスト用
    Serial.print(" / Delay="); Serial.print(latency_ms); Serial.println("ms (Corrected!)");   //<-テスト用

    sendIRPacket(received);    //指揮者へ返送

    unsigned long lowWaitStart = millis();
    while (isIRDetected()) {
      delay(1);
      if (millis() - lowWaitStart > 200) {
        break;
      }
    }
    delay(50);
  }

  lastSendTime_us = lastSendTime_us + (avgBeatInterval_us * 3UL);

  currentBeat = 0;
  countinDone = true;
}

// ─────────────────────────────────────────────────────────────────

void loop() {
  unsigned long now_us = micros();

  // ── 演奏フェーズ: 平均テンポのタイマーで定期送信 ─────────────────
  // 設計書§3.3.2: 予測時刻で発音し指揮者へ返送
  if (countinDone && avgBeatInterval_us > 0) {
    if ((now_us - lastSendTime_us) >= avgBeatInterval_us) {
      printBeatWithNote(currentBeat + 1, scoreIndex);
      scoreIndex++;
      currentBeat = (currentBeat + 1) % 8;
      lastSendTime_us = now_us;

      // 曲が終わったら演奏停止
      if (scoreIndex >= SCORE_LEN) {
        Serial.println("Performance finished.");
        while (true) {}
      }
    }
  }

  // ── 演奏フェーズ中の赤外線受信: テンポ追従用 ────────────────────
  // 設計書§3.2.6.3: テンポ変化にも追従するためウィンドウを随時更新
  if (countinDone && isIRDetected()) { // 修正：A2のアナログ値で受信判定
    int beat = receiveIRPacket();
    now_us = micros();

    if (beat >= 0 && beat < 8) {
      updateTempo(now_us);
    }
    delay(20);
  }
}
