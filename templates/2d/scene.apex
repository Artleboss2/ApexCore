# {{PROJECT_NAME}} - scene 2D (format .apex v2)
# Editable avec ApexEditor ou ApexSceneCheck, chargee par main.cpp.
scene "{{PROJECT_NAME}}" version 2

entity 1 "ground" parent 0
  transform position 0 -0.5 0 rotation 0 0 0 1 scale 24 1 1.6
  mesh box material grass color 0.65 0.82 0.55

entity 2 "platform-left" parent 0
  transform position -4 2 0 rotation 0 0 0 1 scale 3 0.5 1.6
  mesh box material brick color 0.92 0.74 0.56

entity 3 "platform-mid" parent 0
  transform position 3.5 3.6 0 rotation 0 0 0 1 scale 3 0.5 1.6
  mesh box material brick color 0.88 0.68 0.50

entity 4 "platform-right" parent 0
  transform position 9 2.4 0 rotation 0 0 0 1 scale 3.5 0.5 1.6
  mesh box material brick color 0.92 0.74 0.56

entity 5 "platform-high" parent 0
  transform position -10 4.2 0 rotation 0 0 0 1 scale 3 0.5 1.6
  mesh box material brick color 0.88 0.68 0.50

entity 6 "cloud-a" parent 0
  transform position -6 8.5 -1 rotation 0 0 0 1 scale 3.2 0.8 0.6
  mesh sphere material white color 0.95 0.97 1.0

entity 7 "cloud-b" parent 0
  transform position 5 9.2 -1 rotation 0 0 0 1 scale 4.0 0.9 0.6
  mesh sphere material white color 0.92 0.95 1.0
