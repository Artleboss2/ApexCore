# {{PROJECT_NAME}} - scene 3D (format .apex v2)
# Editable avec ApexEditor ou ApexSceneCheck, chargee par main.cpp.
scene "{{PROJECT_NAME}}" version 2

entity 1 "ground" parent 0
  transform position 0 0 0 rotation 0 0 0 1 scale 18 1 14
  mesh quad material grass color 0.62 0.78 0.55

entity 2 "back-wall" parent 0
  transform position 0 1.3 -5.2 rotation 0 0 0 1 scale 11 2.6 0.8
  mesh box material brick color 0.88 0.68 0.54

entity 3 "crate-left" parent 0
  transform position -3.4 0.8 -2.0 rotation 0 0 0 1 scale 1.6 1.6 1.6
  mesh box material wood color 0.85 0.62 0.42

entity 4 "column-right" parent 0
  transform position 3.2 1.6 -2.8 rotation 0 0 0 1 scale 1.2 3.2 1.2
  mesh cylinder material metal color 0.82 0.84 0.90

entity 5 "sphere" parent 0
  transform position -1.2 0.7 1.5 rotation 0 0 0 1 scale 1.4 1.4 1.4
  mesh sphere material metal color 0.78 0.80 0.86

entity 6 "platform" parent 0
  transform position 4.2 0.35 2.0 rotation 0 0 0 1 scale 2.6 0.7 2.6
  mesh box material checker color 0.86 0.86 0.90

entity 7 "sun" parent 0
  transform position 0 6 0 rotation 0 0 0 1 scale 1 1 1
  light directional 1.0 0.95 0.86 2.0
