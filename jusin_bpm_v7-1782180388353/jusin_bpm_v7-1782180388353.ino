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

// ── カウントインフェーズ ──────────────────────────────────────────
// 設計書§3.2.6.2:
//   7,6,5,4,3,2,1,0 の順で受信し、その都度Ackを返送する。
//   受信値が期待値と一致しない場合はカウントインをリセットして待機。
void runCountIn() {
  Serial.println("CountIn phase started.");
  countinReceived = 0;

  while (countinReceived < COUNTIN_BEATS) {

    // 修正：真の「立ち上がりエッジ」を待つ。
    //   (1) まず線がLOWに戻るのを確認してから (2) HIGHを待つ。
    //   これにより、自己反射やしきい値不良で線がHIGHに張り付いた状態を
    //   誤ってスタートビットと解釈し、7を無限にデコードするのを防ぐ。
    unsigned long stuckStart = millis();
    while (isIRDetected()) { // LOWへ戻るのを待つ
      if (millis() - stuckStart > 1000) {
        // 1秒以上HIGHのまま = ハードウェア異常（自己結合 or しきい値）
        Serial.print("  (ERROR) IR line stuck HIGH. raw analogRead(A2)=");
        Serial.println(analogRead(IR_RX_PIN));
        Serial.println("    -> TX LED(11)とRXセンサー(A2)の光学分離、またはIR_THRESHOLDを確認");
        stuckStart = millis(); // 警告は1秒間隔に制限
      }
    }
    while (!isIRDetected()) {} // スタートビット(立ち上がり)待機

    int received = receiveIRPacket();
    unsigned long now_us = micros();

    // 修正：7はカウントイン先頭の値。途中で7が来た場合は
    //       指揮者が再試行(attempt)を始めたとみなし、先頭へ強制再同期する。
    //       これにより片側だけがズレても、指揮者の再送に必ず噛み合って自己回復できる。
    if (received == 7) {
      countinReceived    = 0;
      receivedCount      = 0;
      tsHead             = 0;
      avgBeatInterval_us = 0;
    }

    int expected = COUNTIN_SEQ[countinReceived];

    if (received != expected) {
      // 設計書§3.2.6.2: 期待値と異なる場合はカウントインをリセット
      // （指揮者側が再試行を始めたとみなし、受信カウントを0に戻す）
      Serial.print("CountIn mismatch: got ");
      Serial.print(received);
      Serial.print(", expected ");
      Serial.println(expected);
      countinReceived = 0;
      receivedCount   = 0;
      tsHead          = 0;
      avgBeatInterval_us = 0;
      continue;
    }

    // ── Ack返送 ────────────────────────────────────────────────
    // 受信した値をそのまま返送することで指揮者が照合できる
    sendIRPacket(received);

    Serial.print("CountIn recv: ");
    Serial.print(received);
    Serial.println(" -> Ack sent");

    // タイムスタンプ更新（テンポ計算用）
    updateTempo(now_us);

    // カウントイン中もProcessingへ送出（拍カウンタの同期のため）
    // 7→1拍目、6→2拍目...と変換して送信
    int beatNum = COUNTIN_BEATS - 1 - countinReceived; // 0〜7
    Serial.print("Received Beat: ");
    Serial.println(beatNum + 1);
    currentBeat = (beatNum + 1) % 8;
    lastSendTime_us = now_us;

    countinReceived++;

    // チャタリング防止
    //delay(20);
    // 受信後、信号がLOWに戻るまで待つ
    // タイムアウトを設け、自分のAck送信光を誤検知して固まらないようにする
    unsigned long lowWaitStart = millis();
    while (isIRDetected()) {
      delay(1);
      if (millis() - lowWaitStart > 200) {
        Serial.println("  (warning) IR did not go LOW, forcing continue");
        break;
      }
    }

    // 次の信号まで少し待つ（LOW復帰待ちで既にデバウンス済みなので短くてよい）
    // ※長すぎると次拍処理に食い込むため、マージンを確保して50msに短縮
    delay(50);
  }

  // カウントイン完了
  // 4拍(1小節)後に演奏タイマーが最初に発火するよう lastSendTime_us を未来にずらす
  // (now - lastSendTime) >= avgBeatInterval が初めて成立するのが4拍後になる
  lastSendTime_us = micros() - avgBeatInterval_us + (avgBeatInterval_us * 4UL);
  // 修正：演奏開始時の最初の音が「Beat 1」になるよう拍カウンタを0に揃える
  // （カウントイン最終拍で1になっていたため、以前は最初の音がBeat 2と表示されていた）
  currentBeat = 0;
  countinDone = true;
  Serial.println("CountIn Done. Waiting 4 beats before performance...");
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
