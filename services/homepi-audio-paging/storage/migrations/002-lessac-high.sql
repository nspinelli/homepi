CREATE TABLE IF NOT EXISTS AUDIO_PAGING_SCHEMA_MARK (
  MARK TEXT PRIMARY KEY
);

INSERT OR IGNORE INTO AUDIO_PAGING_VOICES (
  VOICE_ID, DISPLAY_NAME, LANGUAGE_CODE, QUALITY, MODEL_PATH, CONFIG_PATH,
  INSTALLED, IS_DEFAULT, IS_BUNDLED, LAST_USED_AT, CREATED_AT, UPDATED_AT
) VALUES (
  'en_US-lessac-high', 'Lessac', 'en-US', 'high',
  '/var/lib/homepi/paging/voices/en_US-lessac-high.onnx',
  '/var/lib/homepi/paging/voices/en_US-lessac-high.onnx.json',
  1, 1, 1, datetime('now'), datetime('now'), datetime('now')
);

UPDATE AUDIO_PAGING_CONFIG
SET DEFAULT_VOICE_ID = 'en_US-lessac-high',
    ACTIVE_VOICE_ID = 'en_US-lessac-high',
    UPDATED_AT = datetime('now')
WHERE ACTIVE_VOICE_ID = 'en_US-lessac-medium'
  AND NOT EXISTS (
    SELECT 1 FROM AUDIO_PAGING_SCHEMA_MARK WHERE MARK = 'lessac-high-default'
  );

UPDATE AUDIO_PAGING_VOICES
SET IS_DEFAULT = 0, UPDATED_AT = datetime('now')
WHERE VOICE_ID = 'en_US-lessac-medium'
  AND NOT EXISTS (
    SELECT 1 FROM AUDIO_PAGING_SCHEMA_MARK WHERE MARK = 'lessac-high-default'
  );

INSERT OR IGNORE INTO AUDIO_PAGING_SCHEMA_MARK (MARK) VALUES ('lessac-high-default');
