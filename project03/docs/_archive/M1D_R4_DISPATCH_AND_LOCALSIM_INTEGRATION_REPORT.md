# M1D-R4 瀹夊叏鍙戦€侀棬绂佷笌 LocalSim 浜ゆ槗闂幆瀹炴柦鎶ュ憡

鏃ユ湡锛?026-12-14锛圓sia/Tokyo锛? 
浠诲姟缂栧彿锛歚M1D-R4-INTEGRATED-DISPATCH-AND-LOCALSIM`  
浠撳簱锛歚D:\HFT Market Making & Execution Infrastructure`  
鎬ц川锛歊3 鏉′欢鎬у皝鏉?+ R4 JournaledDispatchGate + LocalSim 瀹屾暣浜ゆ槗闂幆 + 闆嗕腑楠屾敹銆?*鏈帴鍏ョ湡瀹?CTP锛屾湭绛惧彂鏈夋晥 RecoveryCertificate锛屾湭瀹炵幇鐢熶骇 DispatchGate 鏀捐锛涙湭 commit R4銆佹湭 push/reset/clean銆?*

---

## 0. 缁撹

**鏈€缁堢粨璁猴細CONDITIONAL PASS銆?*

- R3 宸叉寜鏄庣‘鏂囦欢闆嗗畬鎴愭湰鍦?commit 涓?annotated tag銆?- R4 JournaledDispatchGate銆丼imulationDispatchAuthorization銆丩ocalSim Journaled Runtime銆丏emo銆佽繘绋嬪穿婧?Probe 涓庢晠闅?骞跺彂娴嬭瘯宸插疄鐜般€?- 瀹屾暣 LocalSim 閾捐矾锛堣鎯呭弬鑰冧环 鈫?鍙屽悜鎶ヤ环 鈫?CoreLoop 鈫?Journal 鈫?Durable/ACK 鈫?Gate 鈫?LocalSim 鈫?鍥炴姤 鈫?鎴愪氦 鈫?鎸佷粨 鈫?Replay锛夊凡杩愯閫氳繃銆?- Debug/Release/MSVC ASan 鍏ㄩ噺 **763/763 PASS**锛涙棤 P0/P1銆?- 鏉′欢锛氭湁鏁?RecoveryCertificate 浠嶄笉鍙鍙戯紝鐢熶骇 CTP endpoint 濮嬬粓鍏抽棴锛屾ā鎷熸巿鏉冧负鐙珛 LocalSim-only 鏈哄埗锛岀湡瀹?CTP/鎺夌數/TSan/Soak 鏈獙璇侊紱R4 灏氶渶鏈€缁堢嫭绔嬬‘璁わ紝涓嶈嚜鍔ㄥ皝鏉裤€?
---

## 1. R3 灏佹澘缁撴灉

宸叉牳鏌?R3 鍏ㄩ儴鏂板婧愮爜/娴嬭瘯/鏂囨。鍙婃姤鍛?SHA256锛岀‘璁ゆ棤婕傜Щ銆丷2 灏佹澘婧愮爜鏈彉锛屽苟鏄惧紡鏆傚瓨锛堟湭浣跨敤 `git add .`/`-A`锛夛細

| 椤?| 鍊?|
|---|---|
| R3 commit | `a1f69ffaf4e3c5dbf28079990dbc8dc81eabdc42` |
| commit message | `milestone(project03): conditionally seal M1D R3 reconciliation` |
| annotated tag | `project03-m1d-r3-conditional-sealed` |
| tag object | `4cb8441245d25310c18e3ea316f0ad8dece75ef2` |
| 鍓嶇疆 R2 tag | `project03-m1d-r2-conditional-sealed` 鈫?`8a79c889c20ed47366fbbe8631e6cb24696ead38` |

R3 灏佹澘鑼冨洿锛歊3A 濂戠害銆丷3B0 浜嬪疄鍩虹璁炬柦銆丅1/B2 瀵硅处銆丅3AB Candidate 鍒ゅ畾銆丅3C/D 澶栭儴璇佹嵁闆嗘垚銆佹簮鐮?娴嬭瘯/鏂囨。銆傚皝鏉挎槑纭繚鐣欙細鐪熷疄澶栭儴淇′换/CTP SDK/瑕嗙洊鍗忚/鏈夋晥璇佷功/Candidate 闈炲彂閫佹巿鏉冪瓑闄愬埗銆?
---

## 2. R4 瀹為檯瀹炵幇

鏂板/淇敼鏂囦欢锛?
| 鏂囦欢 | 璇存槑 |
|---|---|
| `include/p03/journaled_dispatch_gate.hpp` | JournaledDispatchGate銆丼imulationDispatchAuthorization銆丣ournal/Recovery evidence銆並ill/Claim/Commit 鐘舵€佹満 |
| `src/journaled_dispatch_gate.cpp` | Gate 瀹炵幇锛涘浐瀹?64 妲姐€佹棤鏂扮嚎绋嬨€佹棤 SDK |
| `include/p03/local_sim_journaled_runtime.hpp` | JournalCoordinator + Gate + LocalSimVenue 鐨勬ā鎷熼棴鐜繍琛屾椂 |
| `src/local_sim_journaled_runtime.cpp` | 璁㈠崟/鎾ゅ崟/鎴愪氦鍥炴姤缁?Journals Durable/ACK銆丟ate銆丩ocalSim 涓?Replay |
| `tests/r4_dispatch_tests.cpp` | 7 涓?Gate/LocalSim/宕╂簝鎭㈠涓撻」 |
| `tests/r4_localsim_demo.cpp` | 鍙噸澶嶈繍琛?Demo 涓庢€ц兘鍩虹嚎鍏ュ彛 |
| `tests/r4_localsim_probe.cpp` | 鐪熷疄瀛愯繘绋嬪穿婧?Probe锛圱erminateProcess 0xC3E0锛?|
| `CMakeLists.txt` | 鏈€灏忔敞鍐?`p03_r4_dispatch`銆乣p03_r4_dispatch_test`銆丏emo銆丳robe |

鍏抽敭 SHA256锛?
```text
89BBB8DE9B72D978AD1E4DE246AE868B4BB25C0A07E686D37779280619116719  project03/CMakeLists.txt
FB7FB408E302C04BD53A2A62B9767B8EF0A5ED9F1D36017A5F6832DE6FD8287A  project03/include/p03/journaled_dispatch_gate.hpp
822703994D7E163911DB132A86ECD39FA0857956208D3A66495BF236FCC6C658  project03/src/journaled_dispatch_gate.cpp
D0C2E419EEF7A26089E001C2406E369BA829DD904B4A230B3101BEAAA1536072  project03/include/p03/local_sim_journaled_runtime.hpp
DA231E60373DF28E1B263ACCFEECB5EB2E804A9FB3921E9979F0D8B5B5608D83  project03/src/local_sim_journaled_runtime.cpp
0CADB0726DB0FB0DE8E4ED65E9FCF370F1C56D2143F852D4D38F96A64E4D7353  project03/tests/r4_dispatch_tests.cpp
6D4EB84FD897ABC1948E1CA29243E2B24A080DD5420CAB7BCFECD9C59420DEBC  project03/tests/r4_localsim_demo.cpp
0708C189F1141563059331D00F6C6F24F20C44DB148C7FA454FFCF29A1A929BB  project03/tests/r4_localsim_probe.cpp
```

鏈慨鏀?CoreLoop/OMS/Risk/Funds/Position 鐢熶骇璇箟銆乂1.1/ADR銆丷2 鎸佷箙鍖栧崗璁紱R2 灏佹澘婧愮爜 hash 鏈彉銆?
---

## 3. JournaledDispatchGate 瀹夊叏濂戠害

Gate 鎺ユ敹锛?
- `DispatchAuthorizationFact`锛堝懡浠?璁㈠崟/棰勭暀/run/scope/strategy/dispatch epoch/required prefix/expiry锛夈€?- `SimulationDispatchAuthorization`锛堥澶栫粦瀹?simulation profile/session銆丷ecoveryEpoch/Loss/Latch銆丆ertificateEvidenceFence銆乻imulation_only=true銆乸roduction_trust=false銆乧ancel 鏍囪锛夈€?- `JournaledGateJournalEvidence`锛坖ournal identity銆亀orker state/fault銆乤cknowledged/durable sequence銆乴ast decision boundary锛夈€?- `JournaledGateRecoveryEvidence`锛圧ecoveryEpoch/Loss/Latch銆並ill銆乸roduction certificate 鏍囧織銆丒videnceFence锛夈€?
Claim/Commit 蹇呴』鍚屾椂婊¤冻锛?
1. Gate open銆侀潪 kill銆侀潪 journal fault锛泈orker Running 涓旀棤 fault銆?2. journal identity 涓?required prefix writer/閰嶇疆涓€鑷淬€?3. `acknowledged_sequence >= required_journal_seq` 涓?`durable_sequence >= required_journal_seq`銆?4. `last_decision_boundary` 瀛樺湪銆佸舰鐘舵湁鏁堛€亀riter 涓€鑷淬€乣last <= durable_sequence`銆?5. 鏈繃鏈燂紱DispatchEpoch/strategy/scope/run/instance 鍖归厤銆?6. Simulation 鎺堟潈鍙厑璁?LocalSimulation endpoint锛宲rofile/session/simulation_only/production_trust 妫€鏌ワ紱Recovery/Loss/Latch/EvidenceFence 閫愰」鍖归厤銆?7. Production endpoint 姘歌繙涓嶅紑鏀撅細娌℃湁鏈夋晥 RecoveryCertificate 绫诲瀷锛宍production_certificate_valid` 甯冨皵涓嶈兘琚敤鏉ユ墦寮€鐢熶骇锛沗enqueue_production` 鎭掕繑鍥?`ProductionCertificateUnavailable`锛孋andidate 涓嶈 Gate 鎺ュ彈銆?8. 閲嶅 claim/commit 琚嫆锛涘閲忓浐瀹?64锛涙湭鐭ュ彂閫佷笉鍙噸璇曘€?
EvidenceFence 浣跨敤 R3 `CertificateEvidenceFence`锛屽寘鍚?Journal/Run/Account/Day/Contracts/Recovery/Loss/Latch/sequence 鐗堟湰/profile/source session锛涗换浣曚笉涓€鑷?fail-closed銆?
---

## 4. Kill / Claim 绾挎€у寲

Gate 鐢ㄥ崟涓€ mutex 淇濇姢鎵€鏈夌姸鎬佽浆绉汇€並ill 鍜岃瘉鎹洿鏂帮細

- **Kill 鍏堜簬 claim**锛歚kill_locked` 鍏抽棴 gate銆乹ueued/claimed permit 鈫?`AbortedBeforeCall`锛涗箣鍚?`claim` 杩斿洖 `Halted/KillActive`锛涗笉浼氳繘鍏ュ閮ㄨ皟鐢ㄣ€?- **Claim 鍏堜簬 Kill**锛歱ermit 涓?`Claimed`锛汯ill 鍚?`try_commit_call` 瑙佺姸鎬佷腑姝紝杩斿洖 `Blocked`锛涙湭璋冪敤澶栭儴銆?- **Commit 鍓?Kill**锛氬悓涓€ mutex 涓嬪厛 Kill 鍒?permit 涓锛涘厛 Commit 鍒欒繘鍏?`CallCommitted`锛孠ill 涓嶆挙閿€宸叉壙璇鸿皟鐢紝鏍囪 `unknown_after_commit=true`锛屼繚鐣欏湪閫斾簨瀹烇紝涓嶅亣瑁?Kill 鑳藉彇娑堛€?- **Commit 鍚庣粨鏋滄湭鐭?*锛歚mark_call_unknown` 淇濈暀 `CallCommitted` + unknown锛涗笉鑷姩閲嶈瘯锛涗粎 `call_returned` 鍙褰曡繑鍥?閿欒銆?- **Kill 鍚?*锛欸ate 涓嶅啀閲嶆柊鎵撳紑锛沯ournal fault 鍚屾牱姘镐箙鍏抽棴鏂?claim锛涘凡 committed/unknown 浠嶅彲琚瀵燂紝涓嶈浼€犱负鎴愬姛銆?- **閲嶅 claim/commit**锛氱姸鎬佹鏌ユ嫆缁濓紱姣?permit 鏈€澶氫竴娆″閮ㄨ皟鐢ㄣ€?- **Latch/Loss/Recovery/Epoch/Fence 鍙樺寲**锛歝laim/commit 閲嶆柊妫€鏌ワ紱涓嶄竴鑷?Aborted/Blocked銆?- **Journal 澶辫触/Worker 鍋滄**锛歚update_evidence` 鍏抽棴 gate锛沜laim 杩斿洖 Halted/JournalFaulted/WorkerNotRunning銆?
璇ヨ瘉鏄庢槸 Gate 灞€閮ㄧ嚎鎬у寲锛汫ate 涓嶆妸 SDK/澶栭儴璋冪敤鍙樻垚涓?Kill 鍘熷瓙锛涘凡杩涘叆涓嶅彲鎾ゅ洖璋冪敤鐨勯『搴忔寜 ADR007 淇濈暀鏈煡/鍦ㄩ€斾簨瀹炪€?
---

## 5. 妯℃嫙涓庣敓浜ф巿鏉冮殧绂?
- 鏂板鐙珛 `SimulationDispatchAuthorization`锛屼粎缁戝畾 `DispatchEndpointKind::LocalSimulation`銆乣p03.localsim.v1` profile/session锛涗笉鏄?RecoveryCertificate锛屼笉浼€犵敓浜т俊浠汇€?- `production_trust=true`銆乣simulation_only=false`銆侀敊璇?profile/session銆丆tpProduction endpoint 鍧囨嫆缁濄€?- Production `enqueue_production` 鎭?Blocked/ProductionCertificateUnavailable锛涚敓浜?gate 姘歌繙 `open=false`锛涜皟鐢ㄨ€呬笉寰楅€氳繃甯冨皵瀛楁鑾峰緱鐢熶骇淇′换銆?- 鏃犳湁鏁?RecoveryCertificate 绛惧彂锛屾棤 Candidate鈫掓巿鏉冭浆鎹紱Candidate 涓嶈兘鐢ㄤ簬 Gate銆?- 鏃犵湡瀹?CTP SDK/鐧诲綍/鍙戦€?鎾ゅ崟锛沗SdkUnavailable` 杈圭晫淇濈暀銆?- 鐪熷疄 CTP 閫傞厤鍣ㄦ棤娉曟帴鍙?SimulationDispatchAuthorization锛歟ndpoint 妫€鏌ヤ笌绫诲瀷闅旂鍦?Gate 鍐咃紱鏈潵 CTP adapter 蹇呴』瀹炵幇鐙珛鐢熶骇璇佷功/鎺堟潈璺緞銆?
---

## 6. LocalSim Demo 杩愯鏂瑰紡

Demo 鍏ュ彛锛圧elease/Debug锛夛細

```powershell
project03/build/Release/p03_r4_localsim_demo.exe
project03/build/Release/p03_r4_localsim_demo.exe --bench
project03/build/Release/p03_r4_localsim_demo.exe --journal <path>
```

榛樿杈撳嚭锛圖ebug/Release 楠岃瘉涓€鑷达級锛?
```text
buy_error=0 buy_order=1 buy_permit=1
sell_error=0 sell_order=2 sell_permit=2
fill1_error=0 fill2_error=0
cancel_error=0 cancel_reports=2
venue_positions=2 venue_frozen=0 venue_orders=2 venue_trades=2 venue_available=999796
gate_total=3 returned=3 aborted=0 open=1 kill=0
replay_status=2 replay_failure=0 replay_orders=2 replay_trades=2 replay_position=2
```

閾捐矾锛氬弬鑰冧环 鈫?涔?鍗栧弻杈规姤浠?鈫?CoreLoop/椋庨櫓 鈫?Journal Durable/ACK 鈫?Gate Claim/Commit 鈫?LocalSim 鎺ユ敹 鈫?WorkingReport 鈫?閮ㄥ垎/瀹屽叏鎴愪氦 TradeReport 鈫?鎸佷粨/璧勯噾 鈫?鍗栧崟鎾ゅ崟锛圕ancelReport+TerminalReport锛夆啋 shutdown 鈫?Replay 鏍￠獙锛圕omplete銆佽鍗?銆佹垚浜?銆佷粖澶?锛夈€?
---

## 7. 鏁呴殰娉ㄥ叆缁撴灉

R4 涓撻」 **7/7 PASS**锛?
1. `R4_gate_simulation_authorization_and_journal_ack`锛氭甯告巿鏉?ACK/durable/decision锛涚己 ACK銆乨ecision 鏈?durable銆亀orker fault 鍧囨嫆缁濄€?2. `R4_gate_duplicate_claim_capacity_and_expiry`锛氶噸澶?claim/commit銆佸閲忔弧銆佽繃鏈熸嫆缁濄€?3. `R4_gate_kill_claim_linearization_and_unknown_commit`锛欿ill 鍓?claim 鍚?commit 鍚庣珵鎬侊紱鏈煡鍙戦€?unknown 鏍囪锛涗笉鍙噸璇曘€?4. `R4_gate_generation_fence_and_environment_fail_closed`锛歊ecovery/Loss/Latch/Fence 涓嶅尮閰嶃€丳roduction blocked銆侀敊璇?profile/trust/simulation flag銆丆TP endpoint 鎷掔粷妯℃嫙鎺堟潈銆?5. `R4_localsim_full_order_fill_position_and_replay`锛氬弻杈规姤浠枫€侀儴鍒?瀹屽叏鎴愪氦銆侀噸澶嶆垚浜ゅ幓閲嶃€佹挙鍗曟垚鍔熴€佹挙鍗曞け璐ワ紙LocalSim CancelReport Rejected锛夈€佹甯?shutdown 鍚?Replay銆?6. `R4_localsim_risk_rejection_and_kill_block`锛氶闄╂嫆鍗曚笉杩涘叆 Gate銆並ill 鍚庢柊鍗曢樆鏂笖鏃?permit銆?7. `R4_localsim_process_crash_then_replay_prefix`锛氱湡瀹炲瓙杩涚▼杩愯璁㈠崟+閮ㄥ垎鎴愪氦鍚?`TerminateProcess(0xC3E0)`锛涙柊杩涚▼ Replay Complete銆佽鍗?銆佹垚浜?銆佷粖澶?锛汮ournal 鍓嶅悗瀛楄妭涓€鑷达紙鍙鎭㈠锛夈€?
琛ュ厖锛欸ate 鍗曞厓娴嬭瘯瑕嗙洊 Journal not ack/durable/decision/worker fault銆乧apacity銆乨uplicate銆乪xpiry銆乫ence/epoch/loss/latch锛汻3/C1/C2/C3 澶辫触娉ㄥ叆浠嶇敱鏃㈡湁娴嬭瘯瑕嗙洊銆?
---

## 8. 鍏ㄩ噺楠岃瘉鐭╅樀

| 閰嶇疆 | 缁撴灉 |
|---|---|
| Debug | **763/763 PASS**锛宔xit 0锛涜仛鍚?761/0/99,723 |
| Release | **763/763 PASS**锛宔xit 0锛涜仛鍚?761/0/99,725 |
| MSVC ASan | **763/763 PASS**锛宔xit 0锛涜仛鍚?761/0/99,717锛泂tderr 0锛涙棤 ASan marker |

- `/W4 /WX`锛氫笁閰嶇疆 warning C=0銆乪rror C=0銆乪rror LNK=0銆?- 鐩稿叧涓撻」锛圧4 + R3 鍏ㄩ儴 + 鎭㈠浜嬪疄/Replay/Coordinator/B4B锛夛細159/159 PASS銆?- ASan 閰嶇疆锛歚/fsanitize=address /Zi`銆乣/INCREMENTAL:NO`銆乣ASAN_OPTIONS=abort_on_error=1`銆?- TSan 鏈墽琛岋紙MSVC 涓嶆彁渚涳紱鐜鏃?clang/g++/WSL锛夈€?- 璇佹嵁锛歚project03/evidence-local/r4/20261214_{debug,release,asan}/` 涓?`20261214/`銆?
---

## 9. 鍒濇鎬ц兘鏁版嵁

鐜锛欼ntel Core i7-14650HX锛?6 鏍?/ 24 閫昏緫澶勭悊鍣紱Windows 11 10.0.26300锛汻AM 16,478,072 KB锛汻elease 鏋勫缓锛坄/O2` 榛樿锛夛紱Demo `--bench`锛涘崟杩涚▼鍚屾璐熻浇锛涙棤鐪熷疄 CTP/缃戠粶銆?
```text
bench_core_step n=5000 p50_us=1.6 p95_us=2.3 p99_us=2.4 p999_us=22.6 max_us=100.2 throughput_per_sec=514361
bench_journaled_order n=20 p50_us=62987.7 p95_us=64287.5 p99_us=64287.5 p999_us=64287.5 max_us=64287.5 throughput_per_sec=15.8962
```

杈圭晫璇存槑锛?
- `bench_core_step`锛氱函鍐呭瓨 `CoreLoop::step(ReferenceMark)`锛?000 鏍锋湰锛屼笉鍖呭惈 Journal/鏂囦欢/Gate/澶栭儴妯″瀷銆?- `bench_journaled_order`锛歚submit_order` 绔埌绔紝鍖呭惈 SubmitOrder 涓?WorkingReport 鐨?Journal Durable/ACK銆丟ate Claim/Commit銆丩ocalSim receive锛?0 鏍锋湰锛涙樉钁楀寘鍚?Win32 鏂囦欢鍚屾/鏃ュ織鎸佷箙鍖栧紑閿€锛屼笉浠ｈ〃绾唴瀛樻牳蹇冨欢杩熴€?- 闃熷垪绉帇锛欸ate 鍥哄畾 64 妲斤紱Journal 鏈夌晫闃熷垪鐢辩幇鏈?Worker 閰嶇疆锛汥emo 鍚屾杩愯鏃犵Н鍘嬨€?- 鐑矾寰勫垎閰嶏細鏈帴鍏ヨ嚜瀹氫箟 allocator 璁℃暟鍣紱浠ｇ爜瀹¤锛欸ate Claim/Commit 浠呭浐瀹氭暟缁勭姸鎬佽浆绉伙紝鏃犲姩鎬佸垎閰嶏紱CoreLoop/Coordinator/Journal 鏃㈡湁璺緞浠嶆寜鏃㈡湁瀹炵幇鍒嗛厤锛涗笉澹扮О闆跺垎閰嶃€?- 鏍锋湰閲忓皬锛堝挨鍏?Journal N=20锛夛紝浠呬綔鍒濆鍩虹嚎锛屼笉鍋?SLA/鏋侀檺缁撹銆?
---

## 10. P0/P1/P2/P3

### P0

鏃犮€傛棤鐪熷疄 CTP/鐢熶骇璁よ瘉/鍙戦€侊紱鐢熶骇 Gate 鏃犳硶鎵撳紑锛涙棤鏈夋晥璇佷功锛涙棤鑷姩閲嶈瘯銆?
### P1

鏈彂鐜般€侴ate 鍦?ACK/durable/decision/worker fault/Kill/Latch/Loss/Recovery/Fence/杩囨湡/閲嶅/瀹归噺/鐜閿欒鍧?fail-closed锛汣andidate 涓嶈兘缁曡繃锛涙ā鎷熸巿鏉冧笉鑳界敤浜?CTP endpoint锛涜繘绋嬪穿婧冨悗 Replay 鍙涓?prefix 涓€鑷淬€?
### P2

1. 鏂板 `SimulationDispatchAuthorization` 鏄?R4 LocalSim-only 鏈€灏忓绾︽墿灞曪紝闇€鐙珛楠屾敹纭鍏朵笉灞炰簬鐢熶骇鎺堟潈璺緞銆?2. 鏈夋晥 RecoveryCertificate 浠嶆湭瀹炵幇/涓嶅彲绛惧彂锛汸roduction endpoint 姘镐箙鍏抽棴銆?3. 鐪熷疄 CTP SDK/鍙鏌ヨ/鍙戦€佷粛缂猴紱 `SdkUnavailable` 淇濈暀銆?4. `EmergencyCancel` 鐗规畩 ADR008 璺緞鏈疄鐜帮紱褰撳墠鎾ゅ崟璧板悓涓€ Gate锛圞ill 鍚庨樆鏂級锛屾湭鎵╁ぇ鐗规潈銆?5. R2 Marker recovery/loss/latch 浠嶄负 0锛涚敓浜?generation source 鏈缓绔嬨€?6. 鏃?TSan/鐪熷疄鎺夌數/Soak/SLA锛涙€ц兘浠呭垵濮嬪熀绾裤€佹牱鏈皬銆?7. 杩愯鏃舵ā鎷熻鍗曠殑 reservation 浠ユ湰鍦版ā鎷?profile 娲剧敓锛坄order.serial + 1`锛夛紝鏈獙璇佺湡瀹?OMS reservation 鏄犲皠锛涗粎 LocalSim銆?8. 鐑矾寰勫垎閰嶆湭閲忓寲璁℃暟銆?
### P3

1. 娌℃湁鐪熷疄 CTP 閫傞厤鍣ㄦ垨鍋?CTP 鍐掑厖锛汣TP capabilities 淇濇寔 unknown銆?2. Demo 浣跨敤纭畾鎬у弻杈规姤浠?helper锛屼笉鏄畬鏁?QuoteStrategy 鍦?Coordinator 鍐呭鐢紙Coordinator 涓嶆毚闇?CoreLoop锛夈€?3. Journal 澶辫触娴嬭瘯鍦?Gate 璇佹嵁灞傝鐩栵紱Runtime 鍐呮敞鍏?Writer 鏁呴殰鏈崟鍒?OOM/allocator 娉ㄥ叆銆?4. Gate 鐢熶骇瀛楁 `production_certificate_valid` 鏁呮剰涓嶈鐢ㄤ簬鎵撳紑鐢熶骇锛岄伩鍏嶅竷灏斾吉閫狅紱鏈潵闇€瑕佺湡瀹?Certificate 绫诲瀷銆?5. 灞€閮?Demo 涓嶆竻鐞嗛粯璁や复鏃?journal锛堢敤鎴峰彲浼?--journal锛夈€?
---

## 11. 鐪熷疄 CTP 鎺ュ叆鍓╀綑鏉′欢

1. 鑾峰彇鐪熷疄 CTP SDK 澶存枃浠?搴?鐗堟湰/鎺ュ彛鏂囨。涓庢祴璇曠幆澧冿紱褰撳墠缂哄け銆?2. 瀹炵幇鍙鏌ヨ閫傞厤锛堝鎵?鎴愪氦/鎸佷粨/璧勯噾銆佷細璇?浜ゆ槗鏃?OrderRef/OrderSysId 鏄犲皠锛夛紝淇濇寔 `ExternalSourceCapabilities` 鐪熷疄鑳藉姏澹版槑銆?3. 澶栭儴瑕嗙洊鍗忚锛氬師瀛愬揩鐓?鏃犳崯娴?鏌ヨ杈圭晫/浼氳瘽閲嶈繛锛涗笉鑳藉嚟鍥哄畾 sleep銆?4. 鐪熷疄鍙椾俊韬唤/Generation/Audit/Loss/Latch 鏉ユ簮锛涙湁鏁?RecoveryCertificate 绫诲瀷涓庣鍙?澶辨晥銆?5. 鐢熶骇 DispatchGate 蹇呴』鐙珛瀹炵幇锛欳ertificate 楠岃瘉銆丣ournal ACK銆丷ecovery/Loss/Latch/Kill銆丒videnceFence銆佸彂閫佸墠閲嶉獙锛涙湰杞?Gate 鐨?production 璺緞鏁呮剰鍏抽棴銆?6. 鐪熷疄鍙戦€?鎾ゅ崟灞?R5 鐙珛鎺堟潈锛涚姝㈡ā鎷熸巿鏉冨崌绾с€?
---

## 12. 鏈€缁堜氦浠樺墿浣欎换鍔?/ R4 鐘舵€?
- R4 鏈疆瀹炵幇鍜?LocalSim 闂幆宸插畬鎴愶紝浣?**涓嶈嚜鍔ㄥ皝鏉?R4**锛涢渶鐙珛楠屾敹纭 SimulationDispatchAuthorization 濂戠害銆丟ate 绾挎€у寲銆佽繘绋嬪穿婧?鎭㈠璇佹嵁鍜屾€ц兘鍩虹嚎銆?- 鏈?commit R4锛涘伐浣滃尯浠?R4 鏂板鏂囦欢 + `CMakeLists.txt` 淇敼锛涙棤 push/reset/clean銆?- R4 鏈€缁堢洰鏍囧凡杈炬垚锛氬彲杩愯銆佸彲婕旂ず銆佸彲鍘嬫祴銆佸彲鏁呴殰娉ㄥ叆鐨勬ā鎷熶氦鏄撶郴缁燂紝鏍稿績/鎸佷箙鍖?鎭㈠/瀵硅处/瀹夊叏妯″潡褰㈡垚瀹屾暣涓氬姟闂幆锛涚敓浜ф巿鏉冧笌鐪熷疄 CTP 缁х画鍏抽棴銆?
---

**鏈€缁堝垽瀹氾細CONDITIONAL PASS銆?* 瀹屾垚鍚庢殏鍋滐紝绛夊緟涓嬩竴闃舵鎺堟潈锛涗笉鎺ュ叆鐪熷疄 CTP锛屼笉绛惧彂鏈夋晥 RecoveryCertificate锛屼笉鏀捐鐢熶骇 Gate銆?