CREATE DATABASE IF NOT EXISTS smartpillbox;
USE smartpillbox;

DROP TABLE IF EXISTS medications;
CREATE TABLE medications (
  id INT AUTO_INCREMENT PRIMARY KEY,
  compartment VARCHAR(2) NOT NULL,         -- C1/C2/C3
  medication_name VARCHAR(100) NOT NULL,
  daily_frequency INT NOT NULL,            -- 1..6
  schedule_times VARCHAR(255) NOT NULL,    -- "08:00, 14:00, 20:00"
  total_pills INT NOT NULL,
  start_date DATETIME,
  end_date DATETIME,
  is_active BOOLEAN DEFAULT TRUE,
  created_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP
);

DROP TABLE IF EXISTS device_status;
CREATE TABLE device_status (
  id INT PRIMARY KEY,
  mode ENUM('normal','filling') DEFAULT 'normal',
  door ENUM('open','closed') DEFAULT 'closed',
  buzzer ENUM('on','off') DEFAULT 'off',
  updated_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP
);

INSERT INTO device_status (id, mode, door, buzzer) VALUES (1,'normal','closed','off');
CREATE INDEX idx_active_comp ON medications(is_active, compartment);
