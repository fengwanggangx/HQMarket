CREATE TABLE IF NOT EXISTS table_user
(
	user_id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
	user VARCHAR(64) NOT NULL,
	password_hash BINARY(32) NOT NULL,
	password_salt BINARY(16) NOT NULL,
	status TINYINT UNSIGNED NOT NULL DEFAULT 1,
	created_at TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP,
	updated_at TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,
	PRIMARY KEY (user_id),
	UNIQUE KEY uk_table_user_user (user)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4 COLLATE=utf8mb4_bin;

CREATE TABLE IF NOT EXISTS market_code (
 code SMALLINT UNSIGNED PRIMARY KEY, short_code VARCHAR(16) COLLATE utf8mb4_bin NOT NULL UNIQUE,
 name_zh VARCHAR(64) NOT NULL
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS security_kind_dic (
 code SMALLINT UNSIGNED PRIMARY KEY, short_code VARCHAR(32) COLLATE utf8mb4_bin NOT NULL UNIQUE,
 name_zh VARCHAR(64) NOT NULL, description VARCHAR(255) NOT NULL
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS security_bord_dic LIKE security_kind_dic;

CREATE TABLE IF NOT EXISTS security (
 code VARCHAR(16) COLLATE utf8mb4_bin NOT NULL, market SMALLINT UNSIGNED NOT NULL,
 name VARCHAR(128) NOT NULL, kind SMALLINT UNSIGNED NOT NULL, board SMALLINT UNSIGNED NULL,
 listed_on DATE NULL, delisted_on DATE NULL, updated_at BIGINT NOT NULL,
 PRIMARY KEY(code, market),
 FOREIGN KEY(market) REFERENCES market_code(code),
 FOREIGN KEY(kind) REFERENCES security_kind_dic(code),
 FOREIGN KEY(board) REFERENCES security_bord_dic(code),
 CHECK (listed_on IS NULL OR delisted_on IS NULL OR listed_on < delisted_on)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS security_daily_status (
 code VARCHAR(16) COLLATE utf8mb4_bin NOT NULL, market SMALLINT UNSIGNED NOT NULL, trading_day DATE NOT NULL,
 trading_status TINYINT UNSIGNED NOT NULL, reference_pre_close BIGINT NULL,
 limit_status TINYINT UNSIGNED NOT NULL, limit_up BIGINT NULL, limit_down BIGINT NULL, updated_at BIGINT NOT NULL,
 PRIMARY KEY(code, market, trading_day), KEY(trading_day),
 FOREIGN KEY(code, market) REFERENCES security(code, market),
 CHECK (trading_status IN (0,1,2)),
 CHECK (reference_pre_close IS NULL OR reference_pre_close > 0),
 CHECK ((limit_status=1 AND limit_up IS NOT NULL AND limit_down IS NOT NULL AND 0<limit_down AND limit_down<=limit_up)
     OR (limit_status IN (0,2) AND limit_up IS NULL AND limit_down IS NULL))
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS industry_dic (
 scheme VARCHAR(32) COLLATE utf8mb4_bin NOT NULL, code VARCHAR(32) COLLATE utf8mb4_bin NOT NULL,
 name VARCHAR(128) NOT NULL, level SMALLINT UNSIGNED NOT NULL,
 index_code VARCHAR(32) COLLATE utf8mb4_bin NULL,
 parent_code VARCHAR(32) COLLATE utf8mb4_bin NULL, updated_at BIGINT NOT NULL,
 PRIMARY KEY(scheme, code), FOREIGN KEY(scheme, parent_code) REFERENCES industry_dic(scheme, code),
 CHECK (level > 0)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS security_industry (
 code VARCHAR(16) COLLATE utf8mb4_bin NOT NULL, market SMALLINT UNSIGNED NOT NULL,
 scheme VARCHAR(32) COLLATE utf8mb4_bin NOT NULL, industry_code VARCHAR(32) COLLATE utf8mb4_bin NOT NULL,
 effective_from DATE NOT NULL, effective_to DATE NULL, updated_at BIGINT NOT NULL,
 PRIMARY KEY(code, market, scheme, industry_code, effective_from), KEY(scheme, industry_code, effective_from),
 FOREIGN KEY(code, market) REFERENCES security(code, market),
 FOREIGN KEY(scheme, industry_code) REFERENCES industry_dic(scheme, code),
 CHECK (effective_to IS NULL OR effective_from < effective_to)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS security_publication (
 dataset VARCHAR(64) COLLATE utf8mb4_bin PRIMARY KEY, version BIGINT UNSIGNED NOT NULL,
 effective_date DATE NOT NULL, content_hash CHAR(64) NOT NULL, published_at BIGINT NOT NULL
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
