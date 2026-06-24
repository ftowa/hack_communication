#include <Arduino.h>

const int PLAYER_COUNT = 1;     //演奏者すに応じて変更

const int IR_TX_PINS[PLAYER_COUNT] = {3};   // 演奏者すに応じて変更

const int IR_ACK_PINS[PLAYER_COUNT] = {A3};  // 演奏者からの受信ピン

const int BPM = 88;
const unsigned long BEAT_INTERVAL_MS = 60000UL / BPM;

const int COUNTIN_BEATS   = 8;
const int MAX_RETRY       = 3;
const int ACK_TIMEOUT_MS  = 300; 

const int BIT_TIME = 20;
const int ACK_THRESHOLD = 300;
const bool ACK_ACTIVE_LOW = true;

int currentBeat = 0;

const int PERFORMANCE_BEATS = 32;
int performanceBeatCount = 0;

void setup() {
  Serial.begin(9600);

  // 修正：4ではなくPLAYER_COUNT回だけ回す
  for (int i = 0; i < PLAYER_COUNT; i++) {
    pinMode(IR_TX_PINS[i], OUTPUT);
    digitalWrite(IR_TX_PINS[i], LOW);

    pinMode(IR_ACK_PINS[i], INPUT);
  }

  Serial.println("Conductor Initialized. BPM: " + String(BPM));

  bool countinSuccess = false;

  for (int attempt = 1; attempt <= MAX_RETRY; attempt++) {
    Serial.print("CountIn attempt ");
    Serial.print(attempt);
    Serial.print(" / ");
    Serial.println(MAX_RETRY);

    countinSuccess = runCountIn();

    if (countinSuccess) {
      Serial.println("CountIn OK. Waiting 4 beats before performance...");
      // カウントイン成功後、4拍(1小節)開けてから演奏開始
      for (int i = 0; i < 4; i++) {
        unsigned long beatStart = millis();
        Serial.print("Wait beat: ");
        Serial.println(i + 1);
        unsigned long elapsed = millis() - beatStart;
        if (elapsed < BEAT_INTERVAL_MS) {
          delay(BEAT_INTERVAL_MS - elapsed);
        }
      }
      Serial.println("Starting performance.");
      break;
    } else {
      Serial.println("CountIn FAILED. Retrying...");
    }
  }

  if (!countinSuccess) {
    Serial.println("ERROR: CountIn failed 3 times. Halting.");
    while (true) {}
  }
}

// ── 3bitパケット送信 ──────────────────────────────────────────────
void sendIRPacket(int pin, int data) {
  digitalWrite(pin, HIGH);
  delay(BIT_TIME);

  for (int i = 2; i >= 0; i--) {
    int bitVal = (data >> i) & 0x01;
    digitalWrite(pin, bitVal);
    delay(BIT_TIME);
  }

  digitalWrite(pin, LOW);
}

// ── アナログACK判定 ─────────────────────────────────────────────
bool isAckDetected(int ackPin) {
  int raw = analogRead(ackPin);

  if (ACK_ACTIVE_LOW) {
    return raw < ACK_THRESHOLD;
  } else {
    return raw > ACK_THRESHOLD;
  }
}

// ── Ack受信 ─────────────────────────────────────────────
// 修正：A3をanalogRead()で読み，ACKを受け取れたか確認する
// 戻り値：何か受信できたら0以上，タイムアウトなら-1
int receiveAck(int ackPin) {
  unsigned long start = millis();

  while (!isAckDetected(ackPin)) {
    if (millis() - start > ACK_TIMEOUT_MS) return -1;
  }

  // スタートビット検出後、1.5ビット分待って最初のデータビット中央へ移動
  // （-2msしてサンプリング群がビット中央に来るよう微調整）
  delay(BIT_TIME + (BIT_TIME / 2) - 2);

  int decoded = 0;

  for (int i = 2; i >= 0; i--) {
    // 修正：ビット中央付近で3回サンプリングして多数決を取る。
    //       立ち下がりエッジやノイズで1点が滑っても正しく読めるようにする。
    int high = 0;
    for (int s = 0; s < 3; s++) {
      if (isAckDetected(ackPin)) high++;
      if (s < 2) delay(2);
    }
    int bitVal = (high >= 2) ? 1 : 0;
    decoded |= (bitVal << i);
    delay(BIT_TIME - 4); // サンプリングで消費した4msを差し引いて次ビット中央へ
  }

  return decoded;
}

// ── カウントイン1回分の実行 ──────────────────────────────────────
bool runCountIn() {
  for (int beat = 7; beat >= 0; beat--) {
    unsigned long beatStart = millis();

    Serial.print("CountIn send: ");
    Serial.println(beat);

    // 修正：4ではなくPLAYER_COUNT回だけ送信
    for (int i = 0; i < PLAYER_COUNT; i++) {
      sendIRPacket(IR_TX_PINS[i], beat);
    }

    // 修正：4ではなくPLAYER_COUNT回だけACK確認
    for (int i = 0; i < PLAYER_COUNT; i++) {
      int ack = receiveAck(IR_ACK_PINS[i]);

      // 修正：
      // 演奏者側は受信したbeatをそのままエコー返送する設計なので，
      // ACKが届いたか(ack < 0)だけでなく，値が一致するか(ack != beat)も照合する。
      // これでハンドシェイクが本来の意味を持ち，演奏者側のデコード成功を確認できる。
      if (ack < 0) {
        Serial.print("  Performer ");
        Serial.print(i);
        Serial.println(" Ack FAILED (timeout)");
        return false;
      }

      if (ack != beat) {
        Serial.print("  Performer ");
        Serial.print(i);
        Serial.print(" Ack MISMATCH: got ");
        Serial.print(ack);
        Serial.print(", expected ");
        Serial.println(beat);
        return false;
      }

      Serial.print("  Performer ");
      Serial.print(i);
      Serial.print(" Ack OK, raw ack = ");
      Serial.println(ack);
    }

    unsigned long elapsed = millis() - beatStart;

    if (elapsed < BEAT_INTERVAL_MS) {
      delay(BEAT_INTERVAL_MS - elapsed);
    }
  }

  return true;
}

// ── 演奏フェーズ ──────────────────────────────────────────────────
void loop() {
  unsigned long startTime = millis();

  // 修正：4ではなくPLAYER_COUNT回だけ送信
  for (int i = 0; i < PLAYER_COUNT; i++) {
    sendIRPacket(IR_TX_PINS[i], currentBeat);
  }

  Serial.print("Sent Beat: ");
  Serial.println(currentBeat + 1);

  currentBeat = (currentBeat + 1) % 8;

  // 修正：曲の総拍数を送り終えたら演奏を停止する（jusinと同時に終了）
  performanceBeatCount++;
  if (performanceBeatCount >= PERFORMANCE_BEATS) {
    Serial.println("Performance finished.");
    while (true) {}
  }

  unsigned long elapsed = millis() - startTime;

  if (elapsed < BEAT_INTERVAL_MS) {
    delay(BEAT_INTERVAL_MS - elapsed);
  }
}
