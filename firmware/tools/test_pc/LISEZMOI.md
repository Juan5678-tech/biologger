# Test sur PC du rapport quotidien
Compile la vraie fonction `dailyReportJson()` (main/report_json.cpp) avec cJSON 1.7.19,
la version fixée dans dependencies.lock.

    curl -LO https://raw.githubusercontent.com/DaveGamble/cJSON/v1.7.19/cJSON.c
    curl -LO https://raw.githubusercontent.com/DaveGamble/cJSON/v1.7.19/cJSON.h
    gcc -c cJSON.c && g++ -std=c++17 -Istub -I. -I../../main test_rapport.cpp ../../main/report_json.cpp cJSON.o -o test_rapport
    ./test_rapport worst                                   # rapport le plus long (32 contacts)
    python3 simule_gembloux.py | ./test_rapport            # 7 rapports FICTIFS (Gembloux)

Les valeurs de simule_gembloux.py sont inventées (hypothèses en commentaire), pas mesurées.
