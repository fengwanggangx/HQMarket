SET @table_user_seed_salt = RANDOM_BYTES(16);

INSERT INTO table_user (`user`, password_hash, password_salt, status)
VALUES ('fengwanggang', UNHEX(SHA2(CONCAT(@table_user_seed_salt, '123456'), 256)), @table_user_seed_salt, 1)
ON DUPLICATE KEY UPDATE user_id = user_id;

SET @table_user_seed_salt = NULL;

INSERT INTO market_code (code,short_code,name_zh) VALUES
 (1,'SSE','上海证券交易所'),(2,'SZSE','深圳证券交易所'),(3,'BSE','北京证券交易所'),(4,'HKEX','香港交易所')
 ON DUPLICATE KEY UPDATE code=market_code.code;

INSERT INTO security_kind_dic (code,short_code,name_zh,description) VALUES
 (1,'a_share','A 股','沪深北上市 A 股'),(2,'index','境内指数','境内行情指数'),
 (3,'fund','场内基金','ETF、LOF、封闭式基金及 REITs'),(4,'convertible_bond','可转债','沪深上市可转债'),
 (5,'hk_stock','港股股票','港交所上市股票'),(6,'hk_other','港股其他证券','港交所非股票证券')
 ON DUPLICATE KEY UPDATE code=security_kind_dic.code;

INSERT INTO security_bord_dic (code,short_code,name_zh,description) VALUES
 (1,'main','主板','沪深港主板'),(2,'chinext','创业板','深圳证券交易所创业板'),
 (3,'star','科创板','上海证券交易所科创板'),(4,'bse','北交所板块','北京证券交易所股票'),
 (5,'gem','GEM','香港交易所 GEM')
 ON DUPLICATE KEY UPDATE code=security_bord_dic.code;
