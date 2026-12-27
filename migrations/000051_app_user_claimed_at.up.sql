-- google-auth#37: владелец почты забрал через Google аккаунт, заведённый на неё по
-- паролю кем-то другим. Здесь — какой захват уже обработан: доступ, розданный до
-- него, снят (src/claim_reset.cpp). NULL — захвата не было.
ALTER TABLE app_user ADD COLUMN claimed_at timestamptz;

COMMENT ON COLUMN app_user.claimed_at IS
    'Claim "claimed_at" последнего обработанного захвата аккаунта через Google (google-auth#37): розданный до него доступ к леджеру снят. NULL — захвата не было.';
