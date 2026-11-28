# Архітектура DewWindow на QP/C

Плата STM32C031C6 працює на48МГц. QP/C8.1.6 використовує офіційний порт FreeRTOS, ядро V11.1.0 і tick1000Гц. Пул подій, черги та стеки статичні. Прикладні AO не використовують mutex, semaphore, task notification чи прямі FreeRTOS-черги.

Формули Magnus і B3950 обчислюються у Q24, вихідні одиниці залишаються0.01°C і0.01г/кг. На1 489 473 точках T/RH/p максимальна похибка відносно незалежного double-розрахунку становить0.005010°C і0.005035г/кг; рішення про допустимість усіх4096 ADC-кодів збігаються з попереднім драйвером. Така арифметика прибирає software floating-point з номінального ARM binary. Порівняння тривалості обчислень із ЛР3/4 враховує цю відмінність; весь виграш не можна приписати лише моделі AO.

| AO | Пріоритет | Власність | Стани |
|---|---:|---|---|
| DHT |5|кадр і таймер DHT22|Idle, Starting, Capturing|
| NTC |4|сума8 ADC і дедлайн|Idle, Sampling|
| Controller |3|значення/вік даних, ризик, LED|Monitoring→Degraded або Healthy→Dry/Approach/Risk|
| BMP |2|калібрування і GPIO-I²C|Idle, Transfer, Converting, Fault|
| Output |1|UART, SPI/SD, журнал і експорт|Active→Ready/Sending; приватний SD protocol state|

Датчики публікують незмінні копії результатів. Controller обчислює Magnus, вологовміст, запас температури та5-секундний гістерезис. Він передає Output запити запису з поколінням епізоду. Output призначає стійкий ID, серіалізує журнал і перевіряє запис читанням.

```mermaid
flowchart LR
 ADC[ADC1 IRQ] --> NTC
 EXTI[EXTI capture] --> Deferred[TIM14 deferred IRQ]
 Deferred --> DHT
 BMP -->|GPIO phase / self-event| BMP
 NTC -->|NTC_VALUE| C[Controller]
 BMP -->|BMP_VALUE| C
 DHT -->|DHT_VALUE| C
 C -->|STORE generation, episode| O[Output]
 C --> LED
 O --> UART[USART2 IRQ]
 O --> SD[SPI1 IRQ / raw SD]
 SD -->|SPI_DONE ticket| O
 O -->|STORE_DONE| C
```

ADC завершує одну апаратну конверсію через IRQ; NTC накопичує8 результатів. EXTI пріоритету0 лише записує фронти DHT. TIM14 пріоритету3 передає готовий кадр через FromISR API. Фронт відпускання лінії самим мастером очищається до ввімкнення захоплення.

BMP виконує один перехід GPIO за self-event і повертається з RTC між фазами. Очікування SCL не містить циклу: окремий крок перевіряє рівень і дедлайн. Внутрішній дедлайн транспорту200мс, watchdog250мс; приймання перевіряється за періодами та строками PRD. TIM3 залишається вільним лічильником1МГц; його CC1 dispatcher у перевіреній конфігурації не викликав IRQ.

Output передає SPI-порції до24байтів і обробляє завершення подією. Скасування змінює ticket, тому пізній SPI_DONE не належить наступному запиту. Старі часові події підтверджуються і відкидаються механізмом QP8.1.6. ISR виконує обмежений крок, а не цикл очікування.

Журнал зберігає секторний формат2048..2113:512байтів, два слоти, sequence/CRC32/marker і readback. Інтерфейс plan/complete_io відокремлює планування від апаратного завершення. Вісім блоків пулу резервуються від приймання UART для критичних ланцюжків.

## Машини станів

### NTC

```mermaid
stateDiagram-v2
    [*] --> Idle
    Idle --> Sampling : SAMPLE, запуск першого ADC і таймера
    Sampling --> Sampling : ADC_DONE 1–7, наступне перетворення
    Sampling --> Idle : ADC_DONE 8, публікація NTC_VALUE
    Sampling --> Idle : SAMPLE_TIMEOUT, скасування ADC і NTC_VALUE з помилкою
```

Повторний SAMPLE під час Sampling збільшує лічильник пропусків. Застарілий SAMPLE_TIMEOUT, доставлений після завершення, підтверджується в Idle.

### DHT

```mermaid
stateDiagram-v2
    [*] --> Idle
    Idle --> Starting : SAMPLE, утримання DATA в LOW
    Starting --> Capturing : DHT_WAKE, відпускання DATA і таймер захоплення
    Capturing --> Idle : DHT_DONE, перевірка кадру та DHT_VALUE
    Capturing --> Idle : DHT_WAKE, тайм-аут кадру
```

### BMP

```mermaid
stateDiagram-v2
    state Sensor {
        [*] --> Idle
        Idle --> Transfer : SAMPLE, початок I2C
        Transfer --> Transfer : I2C_STEP або наступний I2C_DONE
        Transfer --> Converting : I2C_DONE після команди перетворення
        Converting --> Transfer : BMP_WAKE, читання регістра
        Transfer --> Idle : результат вимірювання або помилка даних BMP
        Transfer --> Fault : помилка шини або тайм-аут передачі
        Fault --> Fault : SAMPLE, SDA або SCL утримується в LOW
        Fault --> Transfer : SAMPLE, SDA і SCL у HIGH, повторна ініціалізація BMP
    }
    [*] --> Sensor
    Sensor --> Idle : UART_LINE, ін'єкція NACK або відновлення поза Fault
```

У Transfer подія I2C_STEP виконує один крок GPIO. Помилка шини або тайм-аут завершує передачу, звільняє лінії та надсилає Controller подію BMP_VALUE з кодом помилки. У Fault кожен періодичний SAMPLE перевіряє рівні SDA і SCL. Якщо будь-яка лінія в LOW, власник повертає BMP_VALUE з помилкою без нового обміну. Коли обидві в HIGH, наступний SAMPLE запускає читання ID і калібрування. У Converting таймер відміряє час перетворення перед читанням.

### Controller

```mermaid
stateDiagram-v2
    state Monitoring {
        [*] --> Degraded
        state Healthy {
            Dry
            Approach
            Risk
        }
        Degraded --> Dry : усі канали валідні, суха поверхня
        Degraded --> Approach : усі канали валідні, наближення
        Degraded --> Risk : усі канали валідні, конденсація
        Healthy --> Degraded : помилка каналу або вичерпано вік даних
        Dry --> Approach : поріг наближення
        Dry --> Risk : поріг конденсації
        Approach --> Risk : поріг конденсації
        Approach --> Dry : поріг сухої поверхні
        Risk --> Dry : завершення витримки, суха поверхня
        Risk --> Approach : завершення витримки, наближення
    }
    [*] --> Monitoring
```

Monitoring обробляє NTC_VALUE, BMP_VALUE, DHT_VALUE і періодичний LIVE. Спочатку він оновлює дані та ризик, потім обирає відповідний стан і за потреби надсилає STORE або STATE. CONTROLLER_QUERY повертає стан чи метрики.

### Output

```mermaid
stateDiagram-v2
    state Active {
        [*] --> Ready
        Ready --> Sending : TX-буфер не має місця для наступного запису
        Sending --> Ready : UART_EMPTY, відкладений запис прийнято
    }
    [*] --> Active
```

Спільний стан Active обробляє STORE, SD_WAKE і SPI_DONE незалежно від стану UART. SD_WAKE запускає сканування, наступний крок протоколу або завершення за тайм-аутом. У Sending повідомлення UART відкладаються, а SD продовжує обслуговуватися.

### Тайм-аут SPI та запізніла відповідь

```mermaid
sequenceDiagram
    participant C as Controller
    participant O as Output
    participant IRQ as SPI1 IRQ
    C->>O: STORE з поколінням епізоду
    O->>IRQ: порція X з ticket A
    Note over O: SD_WAKE при тайм-ауті, скасування A
    IRQ-->>O: запізнілий SPI_DONE з A
    Note over O: під час повторного запуску io_mode не SPI
    O->>IRQ: наступна порція з ticket B
    IRQ-->>O: ще один SPI_DONE з A
    Note over O: io_mode SPI, але A ≠ B
    IRQ-->>O: SPI_DONE з B
    O->>O: прийняти байти й перейти до наступної фази
```

Host-тест утримує завершення першої порції довше 30 мс і перевіряє відкидання старого номера під час паузи й після запуску наступної порції. У суперциклі з одним прапорцем готовності для асинхронної операції знадобилася б така сама прив'язка прапорця до покоління. У виміряній ЛР3 SPI обслуговується синхронно, тому запізнілого повідомлення між незалежними обробниками там немає.
